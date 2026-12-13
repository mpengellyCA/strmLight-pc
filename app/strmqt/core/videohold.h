#pragma once

#include "clockestimate.h"
#include "mediaschedule.h"
#include "pictureglide.h"

#include <QtGlobal>

#include <atomic>
#include <cstdint>
#include <functional>
#include <limits>
#include <deque>
#include <mutex>
#include <optional>

namespace StrmQt {

class PlayTogether;

// When each frame of the picture is shown, for players playing together: D
// after the host captured it, on the host's clock, by the same D as the
// sound, so picture and sound keep the lip sync they had on the host. D is
// the audio writer's GlidePlan (the group's line, floored at the sound's own
// delay), taken at the frame's capture time, so the picture glides with the
// sound. With no plan, or the sound not at D, every frame goes at once, as
// upstream. Ported from the Android client's VideoHold.
//
// A frame's capture time is the stream's base (its own MediaSchedule, from
// arrivals) plus its 90 kHz RTP timestamp, unwrapped past 32 bits.
class VideoHold
{
public:
    using HostClockFn = std::function<std::optional<ClockEstimate::Result>()>;

    // A held frame goes to the decoder this long before it is due: decoding
    // takes a few tens of ms.
    static constexpr qint64 kLeadNs = 100'000'000LL;
    // Allowed for decoding and showing, in the latency reported.
    static constexpr qint64 kDecodeNs = 40'000'000LL;
    // Four seconds of 60 fps: more than any D.
    static constexpr int kQueue = 240;
    // Frames before the picture's schedule has its base: a quarter second at
    // 60 fps, so it is known before the sound is at D (about 0.35 s). Fewer
    // than the sound's 50 packets; the base is refined as more arrive.
    static constexpr int kMinFrames = 15;
    // The longest a frame waits for that base while the sound is at D (a
    // stream whose frames say no arrival time never gets one).
    static constexpr qint64 kBaseWaitNs = 1'000'000'000LL;

    // `together` gives the plan the sound plays by and takes the latency; it
    // must outlive this.
    VideoHold(PlayTogether* together, HostClockFn hostClock);
    // The picture stops: it says nothing more of itself (report v4 av), as
    // Android's VideoHold.stop(). SyncSession::stop() calls it.
    void stop();

    // A frame's first packet arrived at receivedNs (0: unknown), stamped
    // rtp90k by the host: its RTP time in ns, unwrapped. Each frame number is
    // counted once. On the thread that receives frames.
    qint64 arrived(uint32_t rtp90k, int frameNumber, qint64 receivedNs);
    // The unwrapped RTP time (ns) nearest the last arrival for a decoded
    // frame's 32-bit timestamp.
    qint64 rtpNsNear(uint32_t rtp90k) const;
    // When to show what the host stamped rtpNs, on this clock; empty for as
    // soon as it can. Where the picture should be (GlidePlan::pictureTargetNs:
    // at D the sound's line and its ease; else as the host's target says, or
    // alone the sound's own delay while something plays), gone to gradually
    // (PictureGlide): a change of where is seconds of frame pacing, never a
    // jump. Worked out once per frame (the glide steps by frame), so asking
    // again for one of the last few gives the same.
    std::optional<qint64> dueNs(qint64 rtpNs, qint64 nowNs);
    // Whether the queue, from the frame stamped headRtpNs to the newest
    // (newestRtpNs), goes to the decoder at once: a switch of the host's from
    // synced to instant (PictureGlide::releaseQueued). Released, those frames
    // have no due from then, so they are not held again once decoded.
    bool releaseQueued(qint64 headRtpNs, qint64 newestRtpNs, qint64 nowNs);
    // When a frame due at dueNs goes to the decoder.
    static qint64 releaseAtNs(qint64 dueNs) { return dueNs - kLeadNs; }
    // The sound plays at D but the picture's base is not known yet: a frame
    // is held (up to kBaseWaitNs) rather than shown ahead of the sound.
    bool waitsForBase(qint64 nowNs) const;
    // The picture's latency, for the host's status, once a second.
    void report(qint64 nowNs);

private:
    PlayTogether* m_Together;
    HostClockFn m_HostClock;
    MediaSchedule m_Schedule;
    // The picture's delay, eased toward its target; the target last worked
    // out; the last frames' dues (rtpNs, due). Under m_Lock.
    PictureGlide m_Glide;
    qint64 m_LastTargetNs = 0;
    // The capture time of the last frame the glide stepped for (an older one
    // asked for again is given the delay as it stands), and stop() called.
    qint64 m_LastSteppedNs = std::numeric_limits<qint64>::min();
    bool m_Stopped = false;
    // An instant frame was shown since the last synced one
    // (PictureGlide::shownInstant), and the newest frame released by a
    // switch to instant (none before). Under m_Lock.
    bool m_ShownInstant = false;
    qint64 m_ReleasedThroughRtpNs = std::numeric_limits<qint64>::min();
    std::deque<std::pair<qint64, std::optional<qint64>>> m_Dues;
    static constexpr size_t kDuesKept = 16;

    mutable std::mutex m_Lock;
    qint64 m_LastRtp = -1;
    qint64 m_Wraps = 0;
    std::atomic<qint64> m_LastUnwrapped{0};
    int m_LastFrameNumber = -1;
    qint64 m_ReportedAt = 0;
};

}
