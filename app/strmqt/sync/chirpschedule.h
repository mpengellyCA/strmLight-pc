#pragma once

// StrmQt fork: the host's calibration chirps for this TV (synced audio stage
// 5), placed in capture time. The host audio stream's Control says which
// chirp starts at which host capture time ("chirps"), and each decoded (or
// concealed) block gets the part of every chirp it holds, to the sample. The
// chirp then crosses the delay, the stretch, the drift trim and the route
// offset as the sound does. A port of Android's
// com.limelight.strmqt.ChirpSchedule (58811a9d).
//
// Entries are merged by (run, at) and dropped only by a cancel of their run,
// by another run (any other id: the host's ids restart with the host), or
// once a block has passed their end. So a run the host grows spot by spot
// (StrmQt cea3716: one spot per "I'm here", every chirp so far resent) needs
// nothing more. control and mix run on the receiver's thread; pending() may
// be read from any.

#include "chirp.h"

#include <QJsonObject>

#include <array>
#include <cstdint>
#include <limits>
#include <mutex>

namespace StrmQt {

class ChirpSchedule
{
public:
    static constexpr int kMax = 32;
    // The host's time while its clock is not known yet.
    static constexpr int64_t kUnknownNs = std::numeric_limits<int64_t>::min();

    // A Control's "chirps"; nowNs is the host's time. Entries outside
    // [nowNs - 2 s, nowNs + 30 s] are dropped, except while nowNs is
    // kUnknownNs (every one is held, for mix to prune by capture time); a
    // newer run replaces; cancel drops its run. Tolerant: a packet without a
    // whole "run" and the "sigs" and "at" arrays is ignored, and so is each
    // entry that is not ["<capture ns>", index of a good sig].
    void control(const QJsonObject& chirps, int64_t nowNs);

    // Adds each chirp overlapping the block of `frames` frames captured from
    // blockCaptureNs into pcm (interleaved int32 at full scale, room for
    // pcmLen ints), saturating after each chirp's add, in every channel but
    // the LFE (channel 2 of 3); skips a chirp with f1 >= rate / 2; prunes
    // ended ones. Returns the frames it changed.
    int mix(int64_t blockCaptureNs, int32_t* pcm, int pcmLen, int frames, int rate, int channels);

    int pending() const;

private:
    void add(int64_t captureNs, const ChirpSpec& spec);
    void prune(int64_t untilNs);

    mutable std::mutex m_Lock;
    bool m_HasRun = false;
    int64_t m_Run = 0;
    int m_Count = 0; // entries, by capture time
    std::array<int64_t, kMax> m_AtNs{};
    std::array<ChirpSpec, kMax> m_Specs{};
    // The end of the last block mixed: a chirp that ended by then has had its last sample.
    int64_t m_HeardUntilNs = kUnknownNs;
    // mix's scratch, so a block allocates nothing.
    std::array<int, kMax> m_Active{};
    std::array<int64_t, kMax> m_FirstFrame{};
    std::array<int64_t, kMax> m_EndFrame{};
};

} // namespace StrmQt
