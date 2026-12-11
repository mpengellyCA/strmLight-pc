#pragma once

#include "latencystats.h"

#include <QtGlobal>

#include <atomic>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <vector>

namespace StrmQt {

// When each block of the StrmQt host's own sound (UDP 8340) is due, and how
// late it came, by the host CLOCK_MONOTONIC time its first sample was
// captured: due at capture time plus D, as late as it arrived after its
// capture. Also the audio writer's small decisions, shared with Moonlight's
// sound. A port of Android's CaptureSchedule (58811a9d); the PC's sink is
// always float, so its 16-bit track's helpers have no counterpart here.
namespace CaptureSchedule {

// No block before: what isStep takes as the previous capture time.
constexpr qint64 kNoCapture = std::numeric_limits<qint64>::min();
// Consecutive blocks whose capture times are this much further apart (or
// closer) than the first one's length are a resync, not drift: the host
// re-anchored its timeline, or blocks were lost and only counted.
constexpr qint64 kStepNs = 1'000'000;

// The host time of frame `frame` of the block captured at captureNs
// (saturating, as a capture time comes off the network).
qint64 hostNs(qint64 captureNs, int frame, int rate);
// The host time that frame is due, delayNs behind.
qint64 dueHostNs(qint64 captureNs, int frame, int rate, qint64 delayNs);
// How late a block arrived after it was captured; never less than 0, since
// an arrival before its capture is only the clock estimate off by a little.
qint64 lateNs(qint64 hostArrivalNs, qint64 captureNs);
// Whether the block captured at captureNs does not follow on from the one
// before it (prevFrames long at prevRate): a resync, taken out at once,
// rather than drift to trim. kNoCapture before is not a step.
bool isStep(qint64 prevCaptureNs, int prevFrames, int prevRate, qint64 captureNs);
// Whether a block whose first frame would be heard errorNs after it is due is
// past due as a whole (its last frame late too): dropped rather than queued,
// so a burst of late blocks after a stall leaves no backlog.
bool pastDue(qint64 errorNs, int frames, int rate);
// Frames in a crossfade of ms at rate, never more than maxFrames, whatever
// rate a session claims.
int crossfadeFrames(int rate, int ms, int maxFrames);
// Whether a sink playing sinkRate and sinkChannels must be rebuilt for a
// block at rate and channels (the sink is float, whatever the depth).
inline bool needsNewSink(int sinkRate, int sinkChannels, int rate, int channels)
{
    return sinkRate != rate || sinkChannels != channels;
}
// int32 samples at full scale (AudioDecoder) as float, ±1 (v / 2^31): 24 bits exactly.
void toFloat(const int32_t* in, int samples, float* out);

// One turn of the writer before a block whose next frame would be heard
// errorNs after it is due (positive late): frames to skip (positive), frames
// of silence to wait (negative; the writer writes at most one silence chunk a
// turn), or -1..1 when it is no jump and the block plays, nudges taking the
// rest. While resync, any error of 2 ms or more is a jump, whatever jumpNs
// says.
int jumpFrames(qint64 errorNs, int rate, qint64 jumpNs, bool resync);
// Whether the writer's next turn still resyncs after one gave jumpFrames: an
// early jump is waited out a silence chunk at a time, and is a resync until
// it is done, so it ends within 2 ms rather than at jumpMs.
inline bool stillResyncing(int jumpFrames) { return jumpFrames < -1; }
// Whether silence the writer writes at D because the next block is not in
// yet makes the next block a resync: for the host's sound, yes; Moonlight's
// sound keeps its nudges, which take such a slip out in about a second.
inline bool starvedResyncs(bool onHostSound) { return onHostSound; }
// Whether the writer may decide at this packet at D whether the player joins
// others it is out of step with (JoinGate::decide): not on Moonlight's sound
// while the host's own is still starting.
inline bool mayDecideJoin(bool onHostSound, bool hostSoundStarting) { return onHostSound || !hostSoundStarting; }

}

// How late the host's blocks came after their capture, for the report (the
// lateness half of Android's CaptureSchedule). arrived() on the writer's
// thread, the rest from any.
class CaptureLateness
{
public:
    // Samples before the report believes them: half a second of 10 ms blocks.
    static constexpr int kMinSamples = 50;

    explicit CaptureLateness(int reportWindowS) : m_Late(reportWindowS) {}

    void setReportWindowS(int windowS) { m_Late.setWindowS(windowS); }
    // The block captured at captureNs reached the writer at hostArrivalNs, localNs here.
    void arrived(qint64 captureNs, qint64 hostArrivalNs, qint64 localNs);
    bool lateKnown() const { return m_Samples.load() >= kMinSamples; }
    // The p (0..1) percentiles of how late blocks came, over the report window; each >= 0.
    std::vector<qint64> latePercentilesNs(qint64 localNowNs, std::initializer_list<double> ps) const;

private:
    LatencyStats m_Late;
    std::atomic<int> m_Samples{0};
};

// The 20 ms between one source and the other (Moonlight's sound and the
// host's), so a switch mid-stream is not heard as a click. The old source's
// next frames (its tail) fade out under whatever is written next, sound or
// silence; the new source fades in over its first frames, whenever they come.
// When both are there at once it is a plain linear crossfade, the two gains
// summing to 1. Float, ±1. Nothing is allocated once it is made.
class Crossfade
{
public:
    // Room for a tail of maxFrames frames of maxChannels channels.
    Crossfade(int maxFrames, int maxChannels);

    // Starts a crossfade: tailFrames frames of the old source from pcm (as
    // many as there are, up to fadeFrames) fade out, and the new source's
    // first fadeFrames frames fade in.
    void start(const float* pcm, int tailFrames, int channels, int fadeFrames);
    // The sink was rebuilt for the new source: the old source's tail cannot go
    // into it and is dropped; the new one fades in over fadeFrames frames.
    void restartFadeIn(int channels, int fadeFrames);
    void reset();
    bool active() const { return m_TailPos < m_TailFrames || m_InPos < m_FadeFrames; }
    // Mixes the first frames of `frames` from in into out (from 0): the new
    // source's if source, else silence. Returns how many it mixed, 0..frames;
    // the caller writes those from out, and the rest from in as they are.
    int mix(const float* in, int frames, bool source, float* out);

private:
    void begin(int tailFrames, int channels, int fadeFrames);

    std::vector<float> m_Tail;
    int m_TailFrames = 0;
    int m_TailPos = 0;
    int m_FadeFrames = 0;
    int m_InPos = 0;
    int m_Channels = 1;
};

}
