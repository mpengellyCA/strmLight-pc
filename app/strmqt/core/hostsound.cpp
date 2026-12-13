#include "hostsound.h"

#include <QDebug>

namespace StrmQt {

HostSound::HostSound(std::function<qint64()> localNs, int reportWindowS)
    : m_LocalNs(std::move(localNs)), m_Lateness(reportWindowS)
{
}

void HostSound::setAudio(audio::StrmQtAudio* audio)
{
    if (!audio) {
        setReceiver(Receiver());
        return;
    }
    setReceiver({[audio] { return audio->playing(); }, [audio] { return audio->starting(); },
                 [audio] { return audio->status(); }, [audio] { return audio->sessions(); }});
}

void HostSound::setReceiver(Receiver receiver)
{
    std::lock_guard<std::mutex> lock(m_Lock);
    m_Receiver = std::move(receiver);
}

bool HostSound::playing() const
{
    std::function<bool()> playing;
    {
        std::lock_guard<std::mutex> lock(m_Lock);
        playing = m_Receiver.playing;
    }
    return playing && playing();
}

bool HostSound::starting() const
{
    std::function<bool()> starting;
    {
        std::lock_guard<std::mutex> lock(m_Lock);
        starting = m_Receiver.starting;
    }
    return starting && starting();
}

QString HostSound::status() const
{
    std::function<QString()> status;
    {
        std::lock_guard<std::mutex> lock(m_Lock);
        status = m_Receiver.status;
    }
    return status ? status() : QStringLiteral("Moonlight's sound (StrmQt's sound did not start)");
}

QString HostSound::countsLine(int lost, int discarded, int pastDue)
{
    return QStringLiteral("%1 lost, %2 discarded joining, %3 past due").arg(lost).arg(discarded).arg(pastDue);
}

void HostSound::setAccepting(bool on)
{
    m_Accepting = on;
    if (!on) {
        clear();
        m_DelayNs = 0;
        m_Settling = false;
    }
}

void HostSound::block(qint64 captureHostNs, const int32_t* pcm, int frames, int rate, int channels, int bits,
                      qint64 arrivalHostNs)
{
    Q_UNUSED(bits); // the sink is float whatever the depth
    countSession();
    if (!m_Accepting.load() || frames <= 0 || channels <= 0) {
        return;
    }
    // A copy: the receiver reuses its buffer.
    auto b = std::make_unique<Block>();
    b->captureNs = captureHostNs;
    b->rate = rate;
    b->channels = channels;
    b->pcm.resize(size_t(frames) * size_t(channels));
    CaptureSchedule::toFloat(pcm, frames * channels, b->pcm.data());
    const qint64 local = m_LocalNs();
    if (arrivalHostNs != audio::StrmQtAudio::kNoTime) {
        // A concealment did not arrive: not counted.
        m_Lateness.arrived(captureHostNs, arrivalHostNs, local);
    }
    m_NewestCaptureNs = captureHostNs;
    std::lock_guard<std::mutex> lock(m_Lock);
    if (int(m_Queue.size()) >= kQueue) {
        if (!m_QueueFullSaid || local - m_QueueFullSaidAt >= 10'000'000'000LL) {
            m_QueueFullSaid = true;
            m_QueueFullSaidAt = local;
            qInfo() << "StrmQt sound: the host's queue is full, blocks dropped";
        }
        return;
    }
    m_Queue.push_back(std::move(b));
}

void HostSound::lost(qint64 captureHostNs, int frames)
{
    Q_UNUSED(captureHostNs);
    Q_UNUSED(frames);
    countSession();
    m_LostBlocks++;
}

void HostSound::joinDiscarded(qint64 captureHostNs, int frames)
{
    Q_UNUSED(captureHostNs);
    Q_UNUSED(frames);
    countSession();
    m_JoinDiscards++;
}

bool HostSound::settling()
{
    return m_Settling.load() && m_Accepting.load();
}

int HostSound::sessions() const
{
    std::function<int()> sessions;
    {
        std::lock_guard<std::mutex> lock(m_Lock);
        sessions = m_Receiver.sessions;
    }
    return sessions ? sessions() : 0;
}

void HostSound::countSession()
{
    const int s = sessions();
    if (s != m_CountedSession) {
        m_CountedSession = s;
        m_LostBlocks = 0;
        m_JoinDiscards = 0;
        // Nor is the newest block of the last session this one's.
        m_NewestCaptureNs = CaptureSchedule::kNoCapture;
    }
}

bool HostSound::takeNewSession()
{
    const int s = sessions();
    if (s == m_WriterSession) {
        return false;
    }
    m_WriterSession = s;
    return true;
}

std::unique_ptr<HostSound::Block> HostSound::poll()
{
    std::lock_guard<std::mutex> lock(m_Lock);
    if (m_Queue.empty()) {
        return nullptr;
    }
    std::unique_ptr<Block> b = std::move(m_Queue.front());
    m_Queue.pop_front();
    return b;
}

void HostSound::clear()
{
    std::lock_guard<std::mutex> lock(m_Lock);
    m_Queue.clear();
    m_NewestCaptureNs = CaptureSchedule::kNoCapture;
}

qint64 HostSound::peekCaptureNs() const
{
    std::lock_guard<std::mutex> lock(m_Lock);
    return m_Queue.empty() ? CaptureSchedule::kNoCapture : m_Queue.front()->captureNs;
}

int HostSound::dropBefore(qint64 captureNs)
{
    std::lock_guard<std::mutex> lock(m_Lock);
    int dropped = 0;
    while (!m_Queue.empty() && m_Queue.front()->captureNs < captureNs) {
        m_Queue.pop_front();
        dropped++;
    }
    return dropped;
}

int HostSound::size() const
{
    std::lock_guard<std::mutex> lock(m_Lock);
    return int(m_Queue.size());
}

bool HostSound::step(qint64 captureNs, int frames, int rate)
{
    const bool stepped = CaptureSchedule::isStep(m_PrevCaptureNs, m_PrevFrames, m_PrevRate, captureNs);
    m_PrevCaptureNs = captureNs;
    m_PrevFrames = frames;
    m_PrevRate = rate > 0 ? rate : 1;
    return stepped;
}

void HostSound::dropStale()
{
    const qint64 newest = m_NewestCaptureNs.load();
    std::lock_guard<std::mutex> lock(m_Lock);
    while (!m_Queue.empty() && newest != CaptureSchedule::kNoCapture) {
        // Capture times come off the network: a difference that overflows is stale too.
        qint64 behind = 0;
        if (!__builtin_sub_overflow(newest, m_Queue.front()->captureNs, &behind) && behind <= kAsapPendingNs) {
            break;
        }
        m_Queue.pop_front();
    }
}

}
