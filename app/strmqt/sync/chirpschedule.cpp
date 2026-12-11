#include "chirpschedule.h"

#include <QJsonArray>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <vector>

namespace StrmQt {

namespace {

constexpr int64_t kNsPerSecond = 1'000'000'000LL;
constexpr int64_t kNsPerMs = 1'000'000LL;
constexpr int64_t kBeforeNowNs = 2 * kNsPerSecond;
constexpr int64_t kAfterNowNs = 30 * kNsPerSecond;
// A capture time this close to the top of the range would overflow its own end (ms ≤ 2000).
constexpr int64_t kLatestNs = std::numeric_limits<int64_t>::max() - 3 * kNsPerSecond;
constexpr double kFullScale = 2147483648.0; // 2^31: pcm is 32-bit at full scale

int64_t floorDiv(int64_t a, int64_t b)
{
    int64_t q = a / b;
    if ((a % b != 0) && ((a < 0) != (b < 0))) {
        q--;
    }
    return q;
}

int64_t saturatingAdd(int64_t a, int64_t b)
{
    int64_t out;
    if (__builtin_add_overflow(a, b, &out)) {
        return b > 0 ? std::numeric_limits<int64_t>::max() : std::numeric_limits<int64_t>::min();
    }
    return out;
}

// Java's Long.parseLong for what the host sends: an optional '-', then digits,
// nothing else (no space, no overflow).
bool parseNs(const QJsonValue& v, int64_t* out)
{
    if (!v.isString()) {
        return false;
    }
    const QByteArray s = v.toString().toLatin1();
    const char* end = s.constData() + s.size();
    const auto r = std::from_chars(s.constData(), end, *out);
    return !s.isEmpty() && r.ec == std::errc() && r.ptr == end;
}

} // namespace

void ChirpSchedule::control(const QJsonObject& chirps, int64_t nowNs)
{
    const QJsonValue runValue = chirps.value(QStringLiteral("run"));
    if (!runValue.isDouble()) {
        return;
    }
    const double r = runValue.toDouble();
    if (r != std::floor(r) || std::abs(r) > double(int64_t(1) << 53)) {
        return;
    }
    const int64_t id = int64_t(r);
    std::lock_guard<std::mutex> lock(m_Lock);
    if (chirps.value(QStringLiteral("cancel")) == QJsonValue(true)) {
        if (m_HasRun && id == m_Run) {
            m_Count = 0;
            m_HasRun = false;
        }
        return;
    }
    const QJsonValue sigsValue = chirps.value(QStringLiteral("sigs"));
    const QJsonValue atValue = chirps.value(QStringLiteral("at"));
    if (!sigsValue.isArray() || !atValue.isArray()) {
        return;
    }
    const QJsonArray sigs = sigsValue.toArray();
    const QJsonArray at = atValue.toArray();
    if (!m_HasRun || id != m_Run) {
        m_Count = 0;
        m_HasRun = true;
        m_Run = id;
    }
    const bool timed = nowNs != kUnknownNs;
    std::vector<std::optional<ChirpSpec>> parsed(size_t(sigs.size()));
    std::vector<bool> tried(size_t(sigs.size()), false);
    for (const QJsonValue& e : at) {
        if (!e.isArray() || e.toArray().size() < 2) {
            continue;
        }
        const QJsonArray pair = e.toArray();
        int64_t captureNs = 0;
        if (!parseNs(pair.at(0), &captureNs) || captureNs == kUnknownNs || captureNs > kLatestNs
            || !pair.at(1).isDouble()) {
            continue;
        }
        const double index = pair.at(1).toDouble();
        if (!(index >= 0 && index < sigs.size()) || index != std::floor(index)) {
            continue;
        }
        const size_t i = size_t(index);
        if (!tried[i]) {
            tried[i] = true;
            parsed[i] = ChirpSpec::fromJson(sigs.at(qsizetype(i)));
        }
        if (!parsed[i]) {
            continue;
        }
        const ChirpSpec& spec = *parsed[i];
        if ((timed
             && (captureNs < saturatingAdd(nowNs, -kBeforeNowNs) || captureNs > saturatingAdd(nowNs, kAfterNowNs)))
            || captureNs + spec.ms * kNsPerMs <= m_HeardUntilNs) {
            continue;
        }
        add(captureNs, spec);
    }
}

int ChirpSchedule::mix(int64_t blockCaptureNs, int32_t* pcm, int pcmLen, int frames, int rate, int channels)
{
    if (pcm == nullptr || frames <= 0 || rate <= 0 || channels <= 0 || int64_t(frames) * channels > pcmLen) {
        return 0;
    }
    std::lock_guard<std::mutex> lock(m_Lock);
    const int64_t blockEndNs = saturatingAdd(blockCaptureNs, (int64_t(frames) * kNsPerSecond + rate - 1) / rate);
    int n = 0;
    int64_t lo = std::numeric_limits<int64_t>::max();
    int64_t hi = std::numeric_limits<int64_t>::min();
    for (int i = 0; i < m_Count && m_AtNs[size_t(i)] < blockEndNs; i++) {
        const ChirpSpec& spec = m_Specs[size_t(i)];
        const int64_t endNs = m_AtNs[size_t(i)] + spec.ms * kNsPerMs;
        if (endNs <= blockCaptureNs || spec.f1 >= rate / 2.0) {
            continue;
        }
        // Here at > blockCaptureNs - 2 s and at < blockEnd: the differences below are small.
        // Frames [first, end) hold the chirp, a frame either side spare (chirpAt is 0 there).
        m_FirstFrame[size_t(n)] = std::max<int64_t>(0, floorDiv((m_AtNs[size_t(i)] - blockCaptureNs) * rate, kNsPerSecond));
        m_EndFrame[size_t(n)] = std::min<int64_t>(frames, floorDiv((endNs - blockCaptureNs) * rate, kNsPerSecond) + 2);
        m_Active[size_t(n)] = i;
        lo = std::min(lo, m_FirstFrame[size_t(n)]);
        hi = std::max(hi, m_EndFrame[size_t(n)]);
        n++;
    }
    int touched = 0;
    const double unitsPerSecond = double(rate) * kNsPerSecond;
    for (int64_t j = lo; j < hi; j++) {
        bool changed = false;
        const int64_t frame = j * channels;
        for (int k = 0; k < n; k++) {
            if (j < m_FirstFrame[size_t(k)] || j >= m_EndFrame[size_t(k)]) {
                continue;
            }
            const int i = m_Active[size_t(k)];
            // t = (b - at)/1e9 + j/rate, as one exact integer over rate*1e9 (the host's): a
            // frame's time is the same whichever block it is mixed in.
            const double t = double((blockCaptureNs - m_AtNs[size_t(i)]) * rate + j * kNsPerSecond) / unitsPerSecond;
            const int64_t add = int64_t(std::floor(chirpAt(m_Specs[size_t(i)], t) * kFullScale + 0.5)); // Java's round
            if (add == 0) {
                continue;
            }
            changed = true;
            for (int c = 0; c < channels; c++) {
                if (channels == 3 && c == 2) {
                    continue; // LFE
                }
                int32_t& s = pcm[frame + c];
                s = int32_t(std::clamp<int64_t>(int64_t(s) + add, std::numeric_limits<int32_t>::min(),
                                                std::numeric_limits<int32_t>::max()));
            }
        }
        if (changed) {
            touched++;
        }
    }
    m_HeardUntilNs = blockEndNs;
    prune(blockEndNs);
    return touched;
}

int ChirpSchedule::pending() const
{
    std::lock_guard<std::mutex> lock(m_Lock);
    return m_Count;
}

// Merged by (run, at): an entry already here stays as it is. Past kMax, the latest is dropped.
void ChirpSchedule::add(int64_t captureNs, const ChirpSpec& spec)
{
    int pos = 0;
    while (pos < m_Count && m_AtNs[size_t(pos)] < captureNs) {
        pos++;
    }
    if (pos < m_Count && m_AtNs[size_t(pos)] == captureNs) {
        return;
    }
    if (m_Count == kMax) {
        if (pos == kMax) {
            return;
        }
        m_Count--;
    }
    for (int i = m_Count; i > pos; i--) {
        m_AtNs[size_t(i)] = m_AtNs[size_t(i - 1)];
        m_Specs[size_t(i)] = m_Specs[size_t(i - 1)];
    }
    m_AtNs[size_t(pos)] = captureNs;
    m_Specs[size_t(pos)] = spec;
    m_Count++;
}

void ChirpSchedule::prune(int64_t untilNs)
{
    int kept = 0;
    for (int i = 0; i < m_Count; i++) {
        if (m_AtNs[size_t(i)] + m_Specs[size_t(i)].ms * kNsPerMs > untilNs) {
            m_AtNs[size_t(kept)] = m_AtNs[size_t(i)];
            m_Specs[size_t(kept)] = m_Specs[size_t(i)];
            kept++;
        }
    }
    m_Count = kept;
}

} // namespace StrmQt
