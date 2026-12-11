#include "capturehelpers.h"

#include "mediaschedule.h"

#include <algorithm>

namespace StrmQt {

namespace {

constexpr qint64 kNsPerSecond = 1'000'000'000;

qint64 saturatingAdd(qint64 a, qint64 b)
{
    qint64 out;
    if (__builtin_add_overflow(a, b, &out)) {
        return b > 0 ? std::numeric_limits<qint64>::max() : std::numeric_limits<qint64>::min();
    }
    return out;
}

} // namespace

int CaptureSchedule::jumpFrames(qint64 errorNs, int rate, qint64 jumpNs, bool resync)
{
    return MediaSchedule::correction(errorNs, rate, resync ? 0 : jumpNs);
}

qint64 CaptureSchedule::hostNs(qint64 captureNs, int frame, int rate)
{
    return saturatingAdd(captureNs, qint64(frame) * kNsPerSecond / rate);
}

qint64 CaptureSchedule::dueHostNs(qint64 captureNs, int frame, int rate, qint64 delayNs)
{
    return saturatingAdd(hostNs(captureNs, frame, rate), delayNs);
}

qint64 CaptureSchedule::lateNs(qint64 hostArrivalNs, qint64 captureNs)
{
    qint64 late;
    if (__builtin_sub_overflow(hostArrivalNs, captureNs, &late)) {
        return hostArrivalNs > captureNs ? std::numeric_limits<qint64>::max() : 0;
    }
    return std::max<qint64>(0, late);
}

bool CaptureSchedule::isStep(qint64 prevCaptureNs, int prevFrames, int prevRate, qint64 captureNs)
{
    if (prevCaptureNs == kNoCapture) {
        return false;
    }
    const qint64 expected = hostNs(prevCaptureNs, prevFrames, prevRate);
    qint64 diff;
    if (__builtin_sub_overflow(captureNs, expected, &diff) || diff == std::numeric_limits<qint64>::min()) {
        return true;
    }
    return std::abs(diff) > kStepNs;
}

bool CaptureSchedule::pastDue(qint64 errorNs, int frames, int rate)
{
    return errorNs >= qint64(frames) * kNsPerSecond / rate;
}

int CaptureSchedule::crossfadeFrames(int rate, int ms, int maxFrames)
{
    return int(std::min<qint64>(maxFrames, qint64(rate) * ms / 1000));
}

void CaptureSchedule::toFloat(const int32_t* in, int samples, float* out)
{
    for (int i = 0; i < samples; i++) {
        out[i] = float(in[i] / 2147483648.0);
    }
}

void CaptureLateness::arrived(qint64 captureNs, qint64 hostArrivalNs, qint64 localNs)
{
    m_Late.add(localNs, CaptureSchedule::lateNs(hostArrivalNs, captureNs));
    int n = m_Samples.load();
    while (n < kMinSamples && !m_Samples.compare_exchange_weak(n, n + 1)) {
    }
}

std::vector<qint64> CaptureLateness::latePercentilesNs(qint64 localNowNs, std::initializer_list<double> ps) const
{
    std::vector<qint64> out = m_Late.percentilesNs(localNowNs, ps);
    for (qint64& v : out) {
        v = std::max<qint64>(0, v);
    }
    return out;
}

Crossfade::Crossfade(int maxFrames, int maxChannels) : m_Tail(size_t(std::max(0, maxFrames * maxChannels))) {}

void Crossfade::begin(int tailFrames, int channels, int fadeFrames)
{
    m_Channels = std::max(1, channels);
    m_FadeFrames = std::max(0, std::min(fadeFrames, int(m_Tail.size()) / m_Channels));
    m_TailFrames = std::max(0, std::min(tailFrames, m_FadeFrames));
    m_TailPos = 0;
    m_InPos = 0;
}

void Crossfade::start(const float* pcm, int tailFrames, int channels, int fadeFrames)
{
    begin(tailFrames, channels, fadeFrames);
    std::copy(pcm, pcm + m_TailFrames * m_Channels, m_Tail.begin());
}

void Crossfade::restartFadeIn(int channels, int fadeFrames)
{
    begin(0, channels, fadeFrames);
}

void Crossfade::reset()
{
    m_TailFrames = m_TailPos = 0;
    m_FadeFrames = m_InPos = 0;
}

int Crossfade::mix(const float* in, int frames, bool source, float* out)
{
    int n = 0;
    while (n < frames && (m_TailPos < m_TailFrames || (source && m_InPos < m_FadeFrames))) {
        const double gainIn = source && m_InPos < m_FadeFrames ? (m_InPos + 1) / double(m_FadeFrames + 1) : 1.0;
        const bool tail = m_TailPos < m_TailFrames;
        const double gainOut = tail ? 1.0 - (m_TailPos + 1) / double(m_TailFrames + 1) : 0.0;
        for (int c = 0; c < m_Channels; c++) {
            const double t = tail ? m_Tail[size_t(m_TailPos * m_Channels + c)] : 0.0;
            out[n * m_Channels + c] = float(in[n * m_Channels + c] * gainIn + t * gainOut);
        }
        if (tail) {
            m_TailPos++;
        }
        if (source && m_InPos < m_FadeFrames) {
            m_InPos++;
        }
        n++;
    }
    return n;
}

}
