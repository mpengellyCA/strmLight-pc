#include "timestretch.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>

namespace StrmQt {

namespace {

// Float sound's full scale on the 16-bit scale everything is held at.
constexpr float kScale = 32768.0f;

int64_t jround(double x)
{
    return int64_t(std::floor(x + 0.5));
}

}

TimeStretch::TimeStretch(int sampleRate, int channels)
    : m_Channels(channels),
      m_Frame(std::max(2, (sampleRate / 50) & ~1)),
      m_Half(m_Frame / 2),
      m_Search(std::max(2, sampleRate * 4 / 1000)),
      m_Rising(size_t(m_Half))
{
    for (int i = 0; i < m_Half; i++) {
        m_Rising[size_t(i)] = float(0.5 - 0.5 * std::cos(M_PI * (i + 0.5) / m_Half));
    }
}

std::vector<int16_t> TimeStretch::process(const int16_t* pcm, int offsetFrames, int frames, double speed)
{
    int n = processInto(pcm, offsetFrames, frames, speed);
    return std::vector<int16_t>(m_Out.begin(), m_Out.begin() + n * m_Channels);
}

std::vector<float> TimeStretch::process(const float* pcm, int offsetFrames, int frames, double speed)
{
    int n = processInto(pcm, offsetFrames, frames, speed);
    return std::vector<float>(m_OutF.begin(), m_OutF.begin() + n * m_Channels);
}

int TimeStretch::processInto(const int16_t* pcm, int offsetFrames, int frames, double speed)
{
    speed = clamp(speed);
    if (speed == 1.0 && !m_Started) {
        std::vector<int16_t> head = flush();
        int headFrames = int(head.size()) / m_Channels;
        ensureOut(headFrames + frames);
        std::copy(head.begin(), head.end(), m_Out.begin());
        std::copy(pcm + offsetFrames * m_Channels, pcm + (offsetFrames + frames) * m_Channels, m_Out.begin() + head.size());
        return headFrames + frames;
    }
    if (room(frames)) {
        for (int i = offsetFrames * m_Channels, o = m_Count * m_Channels; o < (m_Count + frames) * m_Channels; i++, o++) {
            m_In[size_t(o)] = pcm[i];
        }
        mix(frames);
    }
    int n = stretch(frames, speed);
    ensureOut(n);
    for (int i = 0; i < n * m_Channels; i++) {
        m_Out[size_t(i)] = toShort(m_Laid[size_t(i)]);
    }
    return n;
}

int TimeStretch::processInto(const float* pcm, int offsetFrames, int frames, double speed)
{
    speed = clamp(speed);
    if (speed == 1.0 && !m_Started) {
        std::vector<float> head = flushFloat();
        int headFrames = int(head.size()) / m_Channels;
        ensureOutF(headFrames + frames);
        std::copy(head.begin(), head.end(), m_OutF.begin());
        std::copy(pcm + offsetFrames * m_Channels, pcm + (offsetFrames + frames) * m_Channels, m_OutF.begin() + head.size());
        return headFrames + frames;
    }
    if (room(frames)) {
        for (int i = offsetFrames * m_Channels, o = m_Count * m_Channels; o < (m_Count + frames) * m_Channels; i++, o++) {
            m_In[size_t(o)] = pcm[i] * kScale;
        }
        mix(frames);
    }
    int n = stretch(frames, speed);
    ensureOutF(n);
    for (int i = 0; i < n * m_Channels; i++) {
        m_OutF[size_t(i)] = m_Laid[size_t(i)] / kScale;
    }
    return n;
}

double TimeStretch::clamp(double speed)
{
    return std::max(kMinSpeed, std::min(kMaxSpeed, speed));
}

int16_t TimeStretch::toShort(float v)
{
    // Java's Math.round(float): floor(v + 0.5) as an int.
    float r = std::floor(v + 0.5f);
    return int16_t(std::max(-32768.0f, std::min(32767.0f, r)));
}

int TimeStretch::stretch(int frames, double speed)
{
    m_Expected += frames / speed;

    int outLen = 0;
    if (!m_Started && m_Count >= m_Frame) {
        if (size_t((m_Count + m_Half) * m_Channels) > m_Laid.size()) {
            m_Laid.assign(std::max(size_t((m_Count + m_Half) * m_Channels), m_Laid.size() * 2), 0.0f);
        }
        outLen = emitFrames(outLen, m_StartAbs, m_Half);
        m_Started = true;
        m_PrevPos = m_StartAbs;
        m_Nominal = double(m_StartAbs);
    }
    while (m_Started) {
        double next = m_Nominal + m_Half * speed;
        int64_t centre = jround(next);
        int64_t end = m_StartAbs + m_Count;
        if (end < std::max(centre + m_Search + m_Half, m_PrevPos + m_Frame)) {
            break;
        }
        int64_t pos = bestFit(centre);
        if (size_t((outLen + m_Half) * m_Channels) > m_Laid.size()) {
            m_Laid.resize(std::max(m_Laid.size() * 2, size_t((outLen + m_Half) * m_Channels + 4096)));
        }
        outLen = crossfade(outLen, pos);
        m_PrevPos = pos;
        m_Nominal = next;
        trim();
    }
    return outLen;
}

void TimeStretch::ensureOut(int frames)
{
    if (size_t(frames * m_Channels) > m_Out.size()) {
        m_Out.resize(std::max(size_t(frames * m_Channels), m_Out.size() * 2));
    }
}

void TimeStretch::ensureOutF(int frames)
{
    if (size_t(frames * m_Channels) > m_OutF.size()) {
        m_OutF.resize(std::max(size_t(frames * m_Channels), m_OutF.size() * 2));
    }
}

int TimeStretch::heldFrames() const
{
    return int(std::max<int64_t>(0, jround(m_Expected) - m_Emitted));
}

std::vector<int16_t> TimeStretch::flush()
{
    int from = heldFrom();
    std::vector<int16_t> out(static_cast<size_t>((m_Count - from) * m_Channels));
    for (size_t i = 0; i < out.size(); i++) {
        out[i] = toShort(m_In[size_t(from * m_Channels) + i]);
    }
    reset();
    return out;
}

std::vector<float> TimeStretch::flushFloat()
{
    int from = heldFrom();
    std::vector<float> out(static_cast<size_t>((m_Count - from) * m_Channels));
    for (size_t i = 0; i < out.size(); i++) {
        out[i] = m_In[size_t(from * m_Channels) + i] / kScale;
    }
    reset();
    return out;
}

int TimeStretch::heldFrom() const
{
    int64_t from = m_Started ? m_PrevPos + m_Half : m_StartAbs;
    return int(std::min<int64_t>(m_Count, std::max<int64_t>(0, from - m_StartAbs)));
}

void TimeStretch::reset()
{
    m_In.clear();
    m_Mono.clear();
    m_Count = 0;
    m_StartAbs = 0;
    m_Started = false;
    m_PrevPos = 0;
    m_Nominal = 0;
    m_Expected = 0;
    m_Emitted = 0;
}

bool TimeStretch::room(int frames)
{
    if (frames <= 0) {
        return false;
    }
    if (size_t((m_Count + frames) * m_Channels) > m_In.size()) {
        int cap = std::max((m_Count + frames) * 2, 8192);
        m_In.resize(size_t(cap * m_Channels));
        m_Mono.resize(size_t(cap));
    }
    return true;
}

void TimeStretch::mix(int frames)
{
    for (int i = m_Count; i < m_Count + frames; i++) {
        float sum = 0;
        for (int c = 0; c < m_Channels; c++) {
            sum += m_In[size_t(i * m_Channels + c)];
        }
        m_Mono[size_t(i)] = sum / m_Channels;
    }
    m_Count += frames;
}

int TimeStretch::emitFrames(int outLen, int64_t pos, int frames)
{
    std::memcpy(m_Laid.data() + outLen * m_Channels, m_In.data() + (pos - m_StartAbs) * m_Channels,
                sizeof(float) * size_t(frames * m_Channels));
    m_Emitted += frames;
    return outLen + frames;
}

int TimeStretch::crossfade(int outLen, int64_t pos)
{
    int tail = int(m_PrevPos + m_Half - m_StartAbs);
    int head = int(pos - m_StartAbs);
    for (int i = 0; i < m_Half; i++) {
        float up = m_Rising[size_t(i)];
        float down = 1.0f - up;
        for (int c = 0; c < m_Channels; c++) {
            m_Laid[size_t((outLen + i) * m_Channels + c)] = m_In[size_t((tail + i) * m_Channels + c)] * down
                    + m_In[size_t((head + i) * m_Channels + c)] * up;
        }
    }
    m_Emitted += m_Half;
    return outLen + m_Half;
}

int64_t TimeStretch::bestFit(int64_t centre) const
{
    int64_t lo = std::max(centre - m_Search, m_StartAbs);
    int64_t hi = std::max(lo, centre + m_Search);
    int tail = int(m_PrevPos + m_Half - m_StartAbs);
    int64_t best = lo;
    double bestScore = -DBL_MAX;
    // Coarse: every second offset on every second sample. Then settle on the exact one.
    for (int64_t p = lo; p <= hi; p += 2) {
        double s = score(tail, int(p - m_StartAbs));
        if (s > bestScore) {
            bestScore = s;
            best = p;
        }
    }
    int64_t from = std::max(lo, best - 1);
    int64_t to = std::min(hi, best + 1);
    for (int64_t p = from; p <= to; p++) {
        double s = score(tail, int(p - m_StartAbs));
        if (s > bestScore) {
            bestScore = s;
            best = p;
        }
    }
    return best;
}

double TimeStretch::score(int a, int b) const
{
    double cross = 0;
    double energy = 1;
    for (int i = 0; i < m_Half; i += 2) {
        float y = m_Mono[size_t(b + i)];
        cross += m_Mono[size_t(a + i)] * y;
        energy += y * y;
    }
    return cross / std::sqrt(energy);
}

void TimeStretch::trim()
{
    int64_t keep = std::min(m_PrevPos + m_Half, int64_t(m_Nominal) - m_Search);
    int drop = int(std::max<int64_t>(0, keep - m_StartAbs));
    if (drop < 4096) {
        return;
    }
    std::memmove(m_In.data(), m_In.data() + drop * m_Channels, sizeof(float) * size_t((m_Count - drop) * m_Channels));
    std::memmove(m_Mono.data(), m_Mono.data() + drop, sizeof(float) * size_t(m_Count - drop));
    m_Count -= drop;
    m_StartAbs += drop;
}

}
