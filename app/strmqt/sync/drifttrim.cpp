#include "drifttrim.h"

#include <algorithm>
#include <cmath>
#include <type_traits>

namespace StrmQt {

DriftTrim::DriftTrim(int channels, int sampleRate, double maxPpm)
    : m_Channels(channels), m_SampleRate(sampleRate), m_Last(size_t(channels)), m_LastF(size_t(channels)),
      m_MaxPpm(std::max(0.0, maxPpm))
{
}

void DriftTrim::setMaxPpm(double maxPpm)
{
    m_MaxPpm = std::max(0.0, maxPpm);
    m_Ppm = std::clamp(m_Ppm, -m_MaxPpm, m_MaxPpm);
}

void DriftTrim::reset()
{
    m_HaveLast = false;
    m_Position = 0;
}

int DriftTrim::process(const int32_t* in, int frames, int32_t* out, double errorNs)
{
    return resample(in, frames, out, errorNs, false, m_Last);
}

int DriftTrim::process(const float* in, int frames, float* out, double errorNs)
{
    return resample(in, frames, out, errorNs, true, m_LastF);
}

template <typename T>
int DriftTrim::resample(const T* in, int frames, T* out, double errorNs, bool isFloat, std::vector<T>& last)
{
    if (frames <= 0) {
        return 0;
    }
    if (m_MaxPpm <= 0) {
        m_Ppm = 0;
        std::copy(in, in + frames * m_Channels, out);
        reset();
        return frames;
    }
    const double step = control(errorNs, frames);
    if (m_LastFloat != isFloat) {
        m_HaveLast = false;
        m_LastFloat = isFloat;
    }
    double position = m_HaveLast ? m_Position : std::max(0.0, m_Position);
    int written = 0;
    while (position <= frames - 1) {
        const int index = int(std::floor(position));
        const int next = index + 1;
        const double fraction = position - index;
        for (int c = 0; c < m_Channels; c++) {
            const double a = index < 0 ? double(last[size_t(c)]) : double(in[index * m_Channels + c]);
            const double b = next > frames - 1 ? a : double(in[next * m_Channels + c]);
            const double v = a + (b - a) * fraction;
            if constexpr (std::is_same_v<T, float>) {
                out[written * m_Channels + c] = float(v);
            } else {
                out[written * m_Channels + c] = T(std::floor(v + 0.5)); // Java's round; within a and b
            }
        }
        written++;
        position += step;
    }
    std::copy(in + (frames - 1) * m_Channels, in + frames * m_Channels, last.begin());
    m_HaveLast = true;
    m_Position = position - frames;
    return written;
}

double DriftTrim::control(double errorNs, int frames)
{
    const double errorMs = std::isnan(errorNs) ? 0 : errorNs / 1e6;
    const double raw = -(kKpPpmPerMs * errorMs + kKiPpmPerMsS * m_Integral);
    const double clamped = std::clamp(raw, -m_MaxPpm, m_MaxPpm);
    if (clamped == raw) { // anti-windup: no integrating while clamped
        m_Integral += errorMs * (double(frames) / m_SampleRate);
    }
    m_Ppm = clamped;
    return 1 / (1 + m_Ppm / 1e6);
}

}
