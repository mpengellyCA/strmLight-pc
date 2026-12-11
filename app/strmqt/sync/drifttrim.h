#pragma once

#include <cstdint>
#include <vector>

namespace StrmQt {

// Trims the sink clock's drift against the host clock by resampling a few
// ppm, so there is no skipped frame: a PI controller turns the writer's
// timing error into a ppm, and each block is resampled by that ratio,
// linearly between neighbouring frames and across blocks (no click). A port
// of Android's DriftTrim (58811a9d).
//
// errorNs is positive when the writer's output is late against its target.
// The ratio of output frames to input frames is 1 + ppm()/1e6: late means a
// negative ppm, fewer output frames, so the output catches up.
//
// Samples are interleaved int32 at full scale (AudioDecoder), or float (±1)
// by the same algorithm, not rounded. A trim fed one kind and then the other
// does not join the two up (as after reset()). out needs room for
// frames * (1 + maxPpm / 1e6) + 2 frames; nothing is allocated per call.
// reset() follows a jump or the end of a glide: it drops the link to the
// previous block but keeps the integral, which holds the learned drift.
class DriftTrim
{
public:
    // ppm of correction per ms of error, and per ms*s of integrated error.
    static constexpr double kKpPpmPerMs = 100;
    static constexpr double kKiPpmPerMsS = 5;

    DriftTrim(int channels, int sampleRate, double maxPpm);

    // Changes the cap at run time; 0 is no trim (pass-through, no PI).
    void setMaxPpm(double maxPpm);
    // The ratio offset used for the last block, in ppm (negative when late).
    double ppm() const { return m_Ppm; }
    void reset();

    // Updates the controller from errorNs (NaN is 0) and resamples frames
    // [0, frames) of in into out; the frames written.
    int process(const int32_t* in, int frames, int32_t* out, double errorNs);
    int process(const float* in, int frames, float* out, double errorNs);

private:
    template <typename T>
    int resample(const T* in, int frames, T* out, double errorNs, bool isFloat, std::vector<T>& last);
    double control(double errorNs, int frames);

    int m_Channels;
    int m_SampleRate;
    std::vector<int32_t> m_Last;
    std::vector<float> m_LastF;
    bool m_HaveLast = false;
    bool m_LastFloat = false;
    // Where the next output frame falls, in input frames from the next
    // block's first; -1 up to 0 is between the last block's last frame and it.
    double m_Position = 0;
    double m_MaxPpm;
    double m_Integral = 0; // ms * s
    double m_Ppm = 0;
};

}
