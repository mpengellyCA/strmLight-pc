#pragma once

#include "audioscheduler.h"
#include "clockestimate.h"
#include "videohold.h"

#include <QString>

#include <vector>

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>

namespace StrmQt {

namespace audio {
class StrmQtAudio;
}

class HostClock;
class HostSound;
class PlayTogether;
class Prefs;
class TimeResponder;

// Playing together for one stream: the host's clock (UDP), the time
// responder that answers players on this network, the Play together
// reporter, the receiver of the host's own sound (StrmQtAudio, into
// HostSound), and the audio writer, started with the stream and stopped
// with it. The stream's audio and video threads find it through active().
class SyncSession : public std::enable_shared_from_this<SyncSession>
{
public:
    // The parts a stream needs, from what was stored when this computer was
    // paired: none (null) when the host has no time port or no address, so
    // the stream plays as upstream does. The session is not started. The
    // time responder listens on responderPort (UDP 8339; 0 picks one, for a
    // test).
    static std::shared_ptr<SyncSession> forStream(const Prefs& prefs, quint16 responderPort = 8339);

    // From parts made elsewhere (a test). hostClock gives the estimate of
    // the host's clock; nothing here owns what it reads.
    SyncSession(std::shared_ptr<PlayTogether> together, AudioScheduler::HostClockFn hostClock,
                std::function<qint64()> clockNs);
    ~SyncSession(); // stops

    SyncSession(const SyncSession&) = delete;
    SyncSession& operator=(const SyncSession&) = delete;

    // The session the stream plays with now; null when there is none.
    static std::shared_ptr<SyncSession> active();
    // Starts the receiver of the host's own sound with start(): `receiver`
    // starts it into the HostSound given, with the host's clock now (or
    // StrmQtAudio::kNoTime). Without one, Moonlight's sound plays alone.
    using ReceiverStart = std::function<std::unique_ptr<audio::StrmQtAudio>(HostSound*, std::function<qint64()>)>;
    void useHostSound(ReceiverStart receiver);

    // Starts the clock, the responder and the reporter, and makes this the
    // active session (it must be held by a shared_ptr). False when the time responder's port is taken (another
    // StrmLight): the clock and reporter run all the same.
    bool start();
    // Stops everything and is no longer active; the audio writer lets its
    // sink go first, so a renderer can be freed after.
    void stop();

    // The audio writer for Moonlight's sound in this format: made (and
    // started) at the first ask, and kept while the format stays, so a sink
    // rebuilt mid-stream plays on at D.
    std::shared_ptr<AudioScheduler> audioFor(int rate, int channels, int samplesPerFrame);

    // The sound plays through another output (SDL), not together: its writer
    // is let go and its plan cleared, so the picture is not held either.
    void soundNotTogether();

    // When each frame of the picture is shown: the same D as the sound.
    std::shared_ptr<VideoHold> video() const { return m_Video; }
    // Called first thing in stop(), on that thread: for what the stream's
    // code keeps beside the session (its video queue).
    void onStop(std::function<void()> stopping);

    PlayTogether* together() const { return m_Together.get(); }
    // For Settings, which may outlive the stream.
    std::shared_ptr<PlayTogether> sharedTogether() const { return m_Together; }
    // The sound offset set on this device, used until the host keeps one;
    // Settings changes it while the stream runs.
    void setLocalOffsetMs(int ms) { m_LocalOffsetMs->store(ms); }
    std::optional<ClockEstimate::Result> hostClock() const { return m_HostClockFn(); }
    // The stream's first picture is up (once; later calls do nothing).
    void picture();
    // Lines for the performance overlay: where playing together stands.
    QString overlayLines() const;

private:
    std::shared_ptr<PlayTogether> m_Together;
    std::shared_ptr<std::atomic<int>> m_LocalOffsetMs = std::make_shared<std::atomic<int>>(0);
    AudioScheduler::HostClockFn m_HostClockFn;
    std::function<qint64()> m_ClockNs;
    std::unique_ptr<HostClock> m_HostClock;
    std::unique_ptr<TimeResponder> m_Responder;
    std::shared_ptr<VideoHold> m_Video;
    std::vector<std::function<void()>> m_OnStop;
    ReceiverStart m_StartReceiver;
    std::unique_ptr<HostSound> m_HostSound;
    std::unique_ptr<audio::StrmQtAudio> m_Receiver;

    mutable std::mutex m_Lock;
    std::shared_ptr<AudioScheduler> m_Audio;
    int m_AudioRate = 0;
    int m_AudioChannels = 0;
    int m_AudioFrames = 0;
    bool m_Started = false;
    bool m_Stopped = false;
    bool m_Picture = false;
};

}
