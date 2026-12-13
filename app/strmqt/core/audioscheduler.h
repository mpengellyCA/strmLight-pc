#pragma once

#include "capturehelpers.h"
#include "clockestimate.h"
#include "drifttrim.h"
#include "glideplan.h"
#include "joingate.h"
#include "mediaschedule.h"
#include "planfloor.h"
#include "rebuildatd.h"
#include "routeoffset.h"
#include "synctunables.h"
#include "timestretch.h"

#include <QMutex>
#include <QString>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <limits>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

namespace StrmQt {

class HostSound;
class PlayTogether;
class PresentedAudioSink;

// Plays Moonlight's sound at the delay D that the StrmQt host gives every
// player (PlayTogether), so this computer is heard in step with the TVs; or,
// with no D, as soon as it can. Ported from the Android client's audio
// writer (AndroidAudioRenderer.Scheduler).
//
// It plays Moonlight's sound, or the StrmQt host's own (HostSound) while
// that plays, switching with a 20 ms crossfade. The host's blocks are timed
// by their capture time on the host's clock, so they need no Moonlight base;
// in step they are trimmed (DriftTrim) rather than nudged, a block heard
// wholly late is dropped (past due), and the delay they play at goes back to
// the receiver, which conceals and asks again by it.
//
// Each packet's host time is the stream's base (MediaSchedule, from
// arrivals on the host's clock) plus its RTP timestamp; it is due at that
// plus D(t) (GlidePlan), less the output route's offset, on this clock. The
// sink says when the next frame written is heard; the difference is the
// error. Far off, it is taken out at once (frames skipped, or silence
// written); close, a frame at a time from the smoothed error. While D
// glides, the sound goes through TimeStretch at the line's speed. Once a
// second it reports its latency, error and state to PlayTogether.
//
// arrived() runs on the decoder's thread and never blocks; everything else
// runs on the writer's thread (start()), or in pump() turns in a test.
class AudioScheduler
{
public:
    using HostClockFn = std::function<std::optional<ClockEstimate::Result>()>;

    // Two seconds of 5 ms packets: more than any D.
    static constexpr int kQueue = 400;
    // As soon as it can, at most this much waits, as upstream.
    static constexpr qint64 kAsapPendingNs = 40'000'000LL;
    static constexpr qint64 kTimestampEveryNs = 200'000'000LL;
    // Allowed for decoding and handing over, in the latency reported.
    static constexpr qint64 kSlackNs = 2'000'000LL;
    // How much of each timestamp reading (5 a second) goes into frame 0's time.
    static constexpr double kFrameZeroSmoothing = 0.1;
    // Two readings in a row this far off the same way are a step in the
    // output's delay, not jitter: half of each reading goes in until one is
    // within kFrameZeroSettledNs,
    // so the step is seen in about half a second rather than several.
    static constexpr double kFrameZeroStepNs = 4e6;
    static constexpr double kFrameZeroSettledNs = 1e6;
    static constexpr double kFrameZeroStepSmoothing = 0.5;
    // A reading this far off is a real change (an underrun the count missed).
    static constexpr double kFrameZeroJumpNs = 30e6;
    // How much of each packet's error goes into the smoothed one.
    static constexpr double kSmoothing = 0.05;
    // Seconds of measurement before this player's latency is reported.
    static constexpr int kLeadsBeforeReport = 5;
    // Scheduled this long with no jump, a player is in step.
    static constexpr qint64 kInStepNs = 1'000'000'000LL;
    // Packets played as soon as it can before that delay is believed.
    static constexpr int kAsSoonSamples = 20;
    static constexpr qint64 kRouteEveryNs = 1'000'000'000LL;
    // The crossfade between Moonlight's sound and the host's, and its most
    // frames (20 ms at 96 kHz) and channels (7.1).
    static constexpr int kCrossfadeMs = 20;
    static constexpr int kFadeMaxFrames = 96000 * kCrossfadeMs / 1000;
    static constexpr int kFadeMaxChannels = 8;
    // The most frames one of the host's blocks has (Opus's 120 ms).
    static constexpr int kMaxHostFrames = 5760;

    // `together` gives the move and tunables and takes the report; it must
    // outlive this. `offsetMsFor` gives a route's sound offset. `samplesPerFrame`
    // is Moonlight's packet length, which is also the silence chunk.
    AudioScheduler(PlayTogether* together, HostClockFn hostClock, std::function<qint64()> now,
                   std::function<int(const QString&)> offsetMsFor, int rate, int channels, int samplesPerFrame);
    ~AudioScheduler(); // stops

    AudioScheduler(const AudioScheduler&) = delete;
    AudioScheduler& operator=(const AudioScheduler&) = delete;

    // The sink to play on, or none (null) while it is rebuilt. A new sink
    // starts afresh, at D if the writer was at D (RebuildAtD). Waits for the
    // writer's turn in hand, so the old sink can be freed once it returns.
    void setSink(PresentedAudioSink* sink);

    // The host's own sound, played while it plays (null: Moonlight's only).
    // It must outlive this, or be set to null first. Set before start().
    void setHostSound(HostSound* host);

    // On the decoder's thread: never blocks. tsMs is the packet's RTP
    // timestamp (host ms since the stream's sound began); arrivedNs when it
    // arrived on this clock, 0 for one concealed for a lost packet.
    void arrived(const float* pcm, int frames, qint64 tsMs, qint64 arrivedNs);

    // One turn of the writer; how long (ms) to wait before the next, 0 for
    // none.
    int pump();
    // Runs the writer on a thread of its own until stop().
    void start();
    // Stops the writer and clears the plan the picture follows.
    void stop();

    // For the overlay and the tests.
    int jumps() const { return m_Jumps.load(); }
    // Turns the writer's thread has taken.
    int writerTurns() const { return m_WriterTurns.load(); }
    int nudges() const { return m_Nudges.load(); }
    double smoothedErrorMs() const { return m_SmoothedErrorMsShown.load(); }
    bool playingAtD() const { return m_PlayingAtDShown.load(); }
    // Playing the host's own sound now.
    bool onHostSound() const { return m_OnStrm.load(); }
    // The host's blocks dropped as heard wholly late.
    int pastDue() const { return m_PastDue.load(); }

private:
    struct Packet
    {
        std::vector<float> pcm;
        qint64 tsMs = 0;
        qint64 arrivedNs = 0;
        int frames() const;
        int channels = 0;
        // The host's: when its first frame was captured on the host, and its rate.
        bool host = false;
        qint64 captureNs = 0;
        int rate = 0;
    };

    qint64 aheadFrames(const SyncTunables& tunables) const;
    std::unique_ptr<Packet> take();
    std::unique_ptr<Packet> takeHost();
    void switchSource(bool toHost);
    // What the stretch holds goes out, then the next 20 ms of the source
    // playing (m_Packet from m_Frame, then its queue) start fading out; the
    // packet is let go.
    void fadeOut();
    // Synced to instant at the host's mark: the next 20 ms of what was due at
    // D fade out under the instant sound, every block captured before the
    // mark is let go, and it plays as soon as it can from the mark.
    void cutToInstant(qint64 markNs);
    void publishDelay(qint64 delayNs);
    qint64 hostNsOf(const Packet& p, int frame, std::optional<qint64> base) const;
    void onNewSink(qint64 now);
    void noteMove(const DelayMove& move);
    void publishPlan(const std::optional<DelayMove>& prev, const DelayMove& move, bool scheduled);
    // What the receiver is told of the writer settling onto D.
    void publishSettling(bool settling);
    // As soon as it can, the picture waits for its sound: the measured
    // delay, once known, moving only by more than a deadband.
    void publishLipSync();
    // The picture keeps ns while the sound's own delay is measured afresh.
    void seedLipSync(qint64 ns);
    void clearLipSync();
    // What this player says of its sound (report v4 av); once a second.
    void publishAv(qint64 now);
    // Its av mode at D: down to its floor, easing, or at D.
    QString atDMode() const;
    qint64 asSoonNs(qint64 now);
    qint64 scheduledAsSoonNs(qint64 now);
    void measureAsSoon(const Packet& packet, int frame, std::optional<qint64> playAt,
                       const std::optional<ClockEstimate::Result>& clock, std::optional<qint64> base);
    bool noteRoute(qint64 now);
    void noteStep(bool scheduled, bool wantScheduled, qint64 now, const SyncTunables& tunables);
    void applyVolume();
    void play(const Packet& p, int frame, int frames, double speed);
    void endStretch();
    void write(const float* pcm, int frames);
    void writeOut(const float* pcm, int frames);
    void writeSilence(int frames);
    std::optional<qint64> playTimeOfNextWrite(qint64 now);
    void dropStale(qint64 now);
    void noteLead(qint64 now);
    void run();

    PlayTogether* m_Together;
    HostClockFn m_HostClock;
    std::function<qint64()> m_Now;
    int m_Rate;
    int m_Channels;
    int m_SamplesPerFrame;
    std::vector<float> m_Silence;

    // The decoder's thread hands packets over here.
    std::mutex m_QueueLock;
    std::condition_variable m_QueueWake;
    std::deque<std::unique_ptr<Packet>> m_Queue;
    MediaSchedule m_Schedule;

    // The sink, swapped under m_SinkLock, which the writer holds for a turn.
    QMutex m_SinkLock;
    PresentedAudioSink* m_Sink = nullptr;
    bool m_SinkChanged = false;
    bool m_HadSink = false;

    std::thread m_Thread;
    std::atomic<bool> m_Stopped{false};
    bool m_Running = false;

    // The writer's own, from here on.
    TimeStretch m_Stretch;
    RouteOffset m_RouteOffset;
    std::unique_ptr<Packet> m_Packet;
    int m_Frame = 0;
    qint64 m_Written = 0;
    // Scheduled, at most this much is written ahead of what the sink has
    // played (the host's aheadMs): what it holds is latency, which the host
    // would make every player wait for.
    qint64 m_AheadFrames = 0;
    // When frame 0 would be heard, from the sink's timestamps, smoothed.
    double m_FrameZeroNs = 0;
    bool m_FollowingStep = false;
    // The way the last reading was more than kFrameZeroStepNs off (0: not).
    int m_StepSide = 0;
    bool m_HaveFrameZero = false;
    qint64 m_StampReadAt = 0;
    int m_Underruns = 0;
    qint64 m_LeadNs = 0;
    qint64 m_LeadSince = 0;
    qint64 m_LeadMostNs = 0;
    // The last ten seconds' most, of which the median is reported.
    qint64 m_Leads[10] = {};
    int m_LeadCount = 0;
    std::atomic<int> m_WriterTurns{0};
    // The writer waits for a packet (set by pump, on its thread).
    bool m_WakeOnPacket = false;
    // Under m_QueueLock: when a full queue was last logged.
    qint64 m_QueueFullSaidAt = 0;
    std::atomic<int> m_Jumps{0};
    qint64 m_LatePackets = 0;
    std::atomic<int> m_Nudges{0};
    double m_SmoothedErrorNs = 0;
    std::atomic<double> m_SmoothedErrorMsShown{0};
    // Where the sound goes, and its offset: heard this much after the sink
    // says, so written that much earlier.
    QString m_Route = QStringLiteral("other");
    qint64 m_OffsetNs = 0;
    bool m_RouteAsked = false;
    qint64 m_RouteAt = 0;
    // This player's own delay as soon as it can, smoothed; its floor in the
    // plan (PlanFloor); -1 until measured.
    double m_AsSoonMeasuredNs = 0;
    int m_AsSoonSamples = 0;
    qint64 m_PlanAsSoonNs = -1;
    PlanFloor m_Floor;
    std::optional<DelayMove> m_LastMove;
    // A move to 0 has brought this player down the line to its floor.
    bool m_ReachedAsSoon = false;
    std::shared_ptr<const GlidePlan> m_Plan;
    bool m_PlayingAtD = false;
    // The delay and capture time of the last packet played at D.
    qint64 m_LastDelayNs = 0;
    qint64 m_LastHostNs = 0;
    // The glide down to its floor of a player the host dropped to solo
    // while it played at D.
    std::optional<DelayMove> m_SoloDown;
    // This player's ease onto the line (GlidePlan::ease), and whether it has
    // just come to play at D.
    std::optional<DelayMove> m_Ease;
    bool m_EnteringD = false;
    // That entry onto D goes onto the line at once (the host's switch to synced says jump).
    bool m_EnterByJump = false;
    // It played instant since it last played at D (ModePlayhead::fromInstant).
    bool m_FromInstant = false;
    // The plan the last packet at D was played by; null off D. A change of
    // the line under it is eased from where that plan is heard.
    std::shared_ptr<const GlidePlan> m_Followed;
    // A packet has been played at D since it came to D (so m_LastDelayNs is
    // this stay's); waiting at D for a rebuilt sink's time.
    bool m_PlayedAtD = false;
    bool m_WaitingAtD = false;
    // Its mode when it last left D without coming down to its floor (empty:
    // none), and when.
    QString m_LastAtDMode;
    qint64 m_LeftDAtNs = 0;
    // The picture's lip-sync hold while it plays as soon as it can; kNoHold
    // for none.
    static constexpr qint64 kNoHold = std::numeric_limits<qint64>::min();
    qint64 m_LipSyncNs = kNoHold;
    std::atomic<bool> m_PlayingAtDShown{false};
    bool m_Stretching = false;
    // In step: scheduled for a while with no jump.
    qint64 m_ScheduledSince = 0;
    qint64 m_LastJumpAt = 0;
    JoinGate m_Gate;
    bool m_AtLine = false;
    qint64 m_HeardSince = 0;
    bool m_Muted = false;
    std::optional<bool> m_SinkMuted;
    RebuildAtD m_RebuiltAtD;
    // The next block is taken out at once, whatever its error.
    bool m_Resync = false;

    // The host's own sound.
    HostSound* m_Host = nullptr;
    std::atomic<bool> m_OnStrm{false};
    std::atomic<int> m_PastDue{0};
    // The last write was a trimmed block: the next one joins on.
    bool m_TrimmedLast = false;
    Crossfade m_Fade{kFadeMaxFrames, kFadeMaxChannels};
    std::vector<float> m_Faded;
    std::vector<float> m_FadeOut;
    std::unique_ptr<DriftTrim> m_Trim;
    std::vector<float> m_Trimmed;
    int m_HostRateSaidAt = 0;
};

}
