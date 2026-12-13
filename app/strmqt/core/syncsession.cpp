#include "syncsession.h"

#include "hostclock.h"
#include "hostsound.h"
#include "monotonic.h"
#include "playtogether.h"
#include "prefs.h"
#include "strmqtaudio.h"
#include "timeresponder.h"

#include <QDebug>

#include <cmath>

namespace StrmQt {

namespace {

std::mutex s_ActiveLock;
std::weak_ptr<SyncSession> s_Active;

}

std::shared_ptr<SyncSession> SyncSession::forStream(const Prefs& prefs, quint16 responderPort)
{
    QString host = prefs.remoteHost();
    int timePort = prefs.timePort();
    if (host.isEmpty() || timePort <= 0 || timePort > 65535) {
        return nullptr;
    }
    auto clock = std::make_unique<HostClock>(host, quint16(timePort));
    HostClock* reads = clock.get();
    // Read live: Settings may change it while the stream runs.
    auto localOffsetMs = std::make_shared<std::atomic<int>>(prefs.soundOffsetMs());
    auto together = std::make_shared<PlayTogether>(host, prefs.remotePort(), prefs.certFingerprint(), prefs.token(),
                                                   [localOffsetMs]() { return localOffsetMs->load(); },
                                                   []() { return nowNs(); });
    auto session = std::make_shared<SyncSession>(together, [reads]() { return reads->estimate(); },
                                                 []() { return nowNs(); });
    session->m_HostClock = std::move(clock);
    session->m_LocalOffsetMs = localOffsetMs;
    session->m_Responder = std::make_unique<TimeResponder>(responderPort);
    if (!prefs.token().isEmpty() && !prefs.certFingerprint().isEmpty()) {
        // The host's own sound, as Android plays it with Play together on.
        PlayTogether* forMoves = together.get();
        auto subscriber = audio::StrmQtAudio::subscriberFor(host, prefs.remotePort(), prefs.certFingerprint(),
                                                            prefs.token());
        session->useHostSound([=](HostSound* sound, std::function<qint64()> hostNowNs) {
            audio::StrmQtAudio::Env env = audio::StrmQtAudio::Env::defaults();
            env.hostClockId = [reads]() { return reads->clockId(); };
            env.together = [forMoves]() { return forMoves; };
            env.tunables = [forMoves]() { return forMoves->tunables(); };
            env.subscriber = subscriber;
            return audio::StrmQtAudio::start(host, audio::Can::pc(), "auto", sound, std::move(hostNowNs),
                                             [sound]() { return sound->delayNs(); }, std::move(env));
        });
    }
    return session;
}

SyncSession::SyncSession(std::shared_ptr<PlayTogether> together, AudioScheduler::HostClockFn hostClock,
                         std::function<qint64()> clockNs)
    : m_Together(std::move(together)), m_HostClockFn(std::move(hostClock)), m_ClockNs(std::move(clockNs))
{
    m_Video = std::make_shared<VideoHold>(m_Together.get(), m_HostClockFn);
}

void SyncSession::useHostSound(ReceiverStart receiver)
{
    std::lock_guard<std::mutex> lock(m_Lock);
    m_StartReceiver = std::move(receiver);
}

void SyncSession::onStop(std::function<void()> stopping)
{
    std::lock_guard<std::mutex> lock(m_Lock);
    m_OnStop.push_back(std::move(stopping));
}

SyncSession::~SyncSession()
{
    stop();
}

std::shared_ptr<SyncSession> SyncSession::active()
{
    std::lock_guard<std::mutex> lock(s_ActiveLock);
    return s_Active.lock();
}

bool SyncSession::start()
{
    bool responding = true;
    {
        std::lock_guard<std::mutex> lock(m_Lock);
        if (m_Started || m_Stopped) {
            return false;
        }
        m_Started = true;
    }
    if (m_HostClock) {
        m_HostClock->start();
    }
    if (m_Responder) {
        responding = m_Responder->start();
        if (!responding) {
            qWarning() << "StrmQt together: the time port is taken; other players cannot time against this one";
        }
    }
    m_Together->start();
    ReceiverStart startReceiver;
    {
        std::lock_guard<std::mutex> lock(m_Lock);
        startReceiver = m_StartReceiver;
    }
    if (startReceiver) {
        auto sound = std::make_unique<HostSound>(m_ClockNs, m_Together->tunables().reportWindowS);
        AudioScheduler::HostClockFn hostClock = m_HostClockFn;
        std::function<qint64()> clockNs = m_ClockNs;
        std::unique_ptr<audio::StrmQtAudio> receiver = startReceiver(sound.get(), [hostClock, clockNs]() {
            std::optional<ClockEstimate::Result> clock = hostClock();
            return clock ? clock->at(clockNs()) : audio::StrmQtAudio::kNoTime;
        });
        if (receiver) {
            sound->setAudio(receiver.get());
        }
        std::lock_guard<std::mutex> lock(m_Lock);
        m_HostSound = std::move(sound);
        m_Receiver = std::move(receiver);
        if (m_Audio) {
            m_Audio->setHostSound(m_HostSound.get());
        }
    }
    {
        std::lock_guard<std::mutex> lock(s_ActiveLock);
        s_Active = weak_from_this();
    }
    return responding;
}

void SyncSession::stop()
{
    std::shared_ptr<AudioScheduler> audio;
    std::vector<std::function<void()>> onStop;
    std::unique_ptr<audio::StrmQtAudio> receiver;
    HostSound* sound = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_Lock);
        if (m_Stopped) {
            return;
        }
        m_Stopped = true;
        audio = std::move(m_Audio);
        onStop.swap(m_OnStop);
        receiver = std::move(m_Receiver);
        sound = m_HostSound.get();
    }
    if (sound) {
        // The HostSound outlives the receiver: it asks nothing more of it.
        sound->setAudio(nullptr);
    }
    if (receiver) {
        // Nothing reaches the HostSound once this returns.
        receiver->stop();
    }
    for (const std::function<void()>& stopping : onStop) {
        stopping();
    }
    // The picture says nothing more of itself (it may outlive this a moment
    // in a decoder's queue; PlayTogether is not touched from its destructor).
    m_Video->stop();
    {
        // Not active any more, unless another session has started since
        // (or this one is being destroyed, when its weak pointer has expired).
        std::lock_guard<std::mutex> lock(s_ActiveLock);
        std::shared_ptr<SyncSession> current = s_Active.lock();
        if (!current || current.get() == this) {
            s_Active.reset();
        }
    }
    if (audio) {
        audio->setSink(nullptr);
        audio->stop();
        audio->setHostSound(nullptr);
    }
    m_Together->stop();
    if (m_Responder) {
        m_Responder->stop();
    }
    if (m_HostClock) {
        m_HostClock->stop();
    }
}

std::shared_ptr<AudioScheduler> SyncSession::audioFor(int rate, int channels, int samplesPerFrame)
{
    std::lock_guard<std::mutex> lock(m_Lock);
    if (m_Stopped) {
        return nullptr;
    }
    if (m_Audio && m_AudioRate == rate && m_AudioChannels == channels && m_AudioFrames == samplesPerFrame) {
        return m_Audio;
    }
    if (m_Audio) {
        m_Audio->setSink(nullptr);
        m_Audio->stop();
        m_Audio->setHostSound(nullptr);
    }
    PlayTogether* together = m_Together.get();
    m_Audio = std::make_shared<AudioScheduler>(
            together, m_HostClockFn, m_ClockNs, [together](const QString& route) { return together->offsetMsFor(route); },
            rate, channels, samplesPerFrame);
    m_Audio->setHostSound(m_HostSound.get());
    m_AudioRate = rate;
    m_AudioChannels = channels;
    m_AudioFrames = samplesPerFrame;
    m_Audio->start();
    return m_Audio;
}

void SyncSession::soundNotTogether()
{
    std::shared_ptr<AudioScheduler> audio;
    {
        std::lock_guard<std::mutex> lock(m_Lock);
        audio = std::move(m_Audio);
        m_AudioRate = m_AudioChannels = m_AudioFrames = 0;
    }
    if (audio) {
        // Stopped, its plan is cleared: the picture goes at once, as the sound.
        audio->setSink(nullptr);
        audio->stop();
        audio->setHostSound(nullptr);
    }
}

void SyncSession::picture()
{
    {
        std::lock_guard<std::mutex> lock(m_Lock);
        if (m_Picture) {
            return;
        }
        m_Picture = true;
    }
    m_Together->setPicture();
}

QString SyncSession::overlayLines() const
{
    std::shared_ptr<AudioScheduler> audio;
    {
        std::lock_guard<std::mutex> lock(m_Lock);
        audio = m_Audio;
    }
    QString together;
    DelayMove move = m_Together->move();
    if (!m_Together->answered()) {
        together = QStringLiteral("Together: waiting for StrmQt");
    }
    else if (move.toMs() <= 0 && move.fromMs() <= 0) {
        together = QStringLiteral("Together: as soon as it can");
    }
    else if (audio && audio->playingAtD()) {
        together = QStringLiteral("Together: %1 ms behind the host, %2%3 ms off%4")
                .arg(move.toMs())
                .arg(audio->smoothedErrorMs() >= 0 ? "+" : "")
                .arg(audio->smoothedErrorMs(), 0, 'f', 1)
                .arg(m_Together->holding() ? ", syncing" : "");
    }
    else {
        together = QStringLiteral("Together: %1 ms behind the host, not in step yet").arg(move.toMs());
    }
    QString clock = m_HostClock ? m_HostClock->describe() : QStringLiteral("StrmQt clock: none");
    QString sound;
    {
        std::lock_guard<std::mutex> lock(m_Lock);
        if (m_HostSound) {
            sound = QStringLiteral("Sound: ") + m_HostSound->status() + QLatin1Char('\n');
            if (audio && audio->onHostSound()) {
                sound += QStringLiteral("Blocks: ")
                         + HostSound::countsLine(m_HostSound->lostBlocks(), m_HostSound->joinDiscards(),
                                                 audio->pastDue())
                         + QLatin1Char('\n');
            }
        }
    }
    return together + QLatin1Char('\n') + clock + QLatin1Char('\n') + sound;
}

}
