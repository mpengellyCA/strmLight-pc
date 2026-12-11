#include "fakeaudiohost.h"

#include <QJsonDocument>

#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>

using namespace StrmQt::audio;

const QByteArray FakeAudioHost::kAudibleChirp = R"({"f0":1500,"f1":15000,"ms":200,"fadeMs":5,"db":-12})";

FakeAudioHost::FakeAudioHost()
{
    m_Fd = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ::bind(m_Fd, reinterpret_cast<const sockaddr*>(&local), sizeof(local));
    socklen_t len = sizeof(local);
    ::getsockname(m_Fd, reinterpret_cast<sockaddr*>(&local), &len);
    m_Port = ntohs(local.sin_port);
    timeval wait{0, 20'000};
    ::setsockopt(m_Fd, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof(wait));
    m_Thread = std::thread([this] { receive(); });
}

FakeAudioHost::~FakeAudioHost()
{
    m_Stopped = true;
    m_Thread.join();
    ::close(m_Fd);
}

void FakeAudioHost::setFormat(const QString& format, int rate, int channels, int blockFrames)
{
    std::lock_guard<std::mutex> lock(m_Lock);
    m_Format = format;
    m_Rate = rate;
    m_Channels = channels;
    m_BlockFrames = blockFrames;
}

void FakeAudioHost::setClockId(const QString& clockId)
{
    std::lock_guard<std::mutex> lock(m_Lock);
    m_ClockId = clockId;
}

QByteArray FakeAudioHost::subscribe()
{
    std::lock_guard<std::mutex> lock(m_Lock);
    QByteArray k(16, 0);
    for (char& b : k) {
        b = char(m_Random() & 0xff);
    }
    const quint32 salt = quint32(m_Random());
    m_Session++;
    m_Key = SessionKey{k, salt};
    return "{\"session\":" + QByteArray::number(m_Session) + ",\"key\":\"" + k.toBase64() + "\",\"salt\":"
            + QByteArray::number(salt) + ",\"format\":\"" + m_Format.toUtf8() + "\",\"rate\":"
            + QByteArray::number(m_Rate) + ",\"channels\":" + QByteArray::number(m_Channels) + ",\"blockFrames\":"
            + QByteArray::number(m_BlockFrames) + ",\"port\":" + QByteArray::number(m_Port) + ",\"clockId\":\""
            + m_ClockId.toUtf8() + "\"}";
}

quint32 FakeAudioHost::session() const
{
    std::lock_guard<std::mutex> lock(m_Lock);
    return m_Session;
}

SessionKey FakeAudioHost::key() const
{
    std::lock_guard<std::mutex> lock(m_Lock);
    return m_Key;
}

void FakeAudioHost::receive()
{
    QByteArray buf(kMaxDatagram + 1, 0);
    while (!m_Stopped.load()) {
        sockaddr_in from{};
        socklen_t len = sizeof(from);
        const ssize_t n = ::recvfrom(m_Fd, buf.data(), size_t(buf.size()), 0, reinterpret_cast<sockaddr*>(&from), &len);
        if (n < 0) {
            continue;
        }
        std::lock_guard<std::mutex> lock(m_Lock);
        const auto o = open(QByteArrayView(buf.constData(), n), m_Key);
        if (m_Key.key.isEmpty() || !o || o->first.session != m_Session) {
            continue;
        }
        Got got;
        got.header = o->first;
        if (o->first.kind == Kind::Hello) {
            m_Peer = from;
            got.json = QJsonDocument::fromJson(o->second).object();
            m_Hellos.push_back(got);
        } else if (o->first.kind == Kind::Nack) {
            got.pairs = parseNack(o->second);
            m_Nacks.push_back(got);
        } else {
            continue;
        }
        m_Arrived.notify_all();
    }
}

std::optional<FakeAudioHost::Got> FakeAudioHost::take(std::deque<Got>& queue, int timeoutMs)
{
    std::unique_lock<std::mutex> lock(m_Lock);
    if (!m_Arrived.wait_for(lock, std::chrono::milliseconds(timeoutMs), [&] { return !queue.empty(); })) {
        return std::nullopt;
    }
    Got got = queue.front();
    queue.pop_front();
    return got;
}

std::optional<FakeAudioHost::Got> FakeAudioHost::hello(int timeoutMs)
{
    return take(m_Hellos, timeoutMs);
}

std::optional<FakeAudioHost::Got> FakeAudioHost::nack(int timeoutMs)
{
    return take(m_Nacks, timeoutMs);
}

QByteArray FakeAudioHost::pcm16(int base) const
{
    int frames, channels;
    {
        std::lock_guard<std::mutex> lock(m_Lock);
        frames = m_BlockFrames;
        channels = m_Channels;
    }
    QByteArray b(frames * channels * 2, 0);
    for (int f = 0; f < frames; f++) {
        for (int c = 0; c < channels; c++) {
            const int v = base + f;
            const int o = (f * channels + c) * 2;
            b[o] = char(v & 0xff);
            b[o + 1] = char((v >> 8) & 0xff);
        }
    }
    return b;
}

QList<QByteArray> FakeAudioHost::seal(quint32 session, qint64 seq, qint64 captureNs, const QByteArray& payload,
                                      Format format, const SessionKey& key, int frames) const
{
    const int count = int((payload.size() + kMaxPlain - 1) / kMaxPlain);
    const int size = int((payload.size() + count - 1) / count);
    QList<QByteArray> out;
    for (int i = 0; i < count; i++) {
        Header h;
        h.kind = Kind::Audio;
        h.session = session;
        h.seq = quint32(seq);
        h.captureNs = captureNs;
        h.frames = quint16(frames);
        h.format = format;
        h.fragIndex = quint8(i);
        h.fragCount = quint8(count);
        out.append(StrmQt::audio::seal(h, payload.mid(i * size, size), key));
    }
    return out;
}

QList<QByteArray> FakeAudioHost::block(qint64 seq, qint64 captureNs, int base) const
{
    int frames;
    {
        std::lock_guard<std::mutex> lock(m_Lock);
        frames = m_BlockFrames;
    }
    return seal(session(), seq, captureNs, pcm16(base), Format::Pcm16, key(), frames);
}

QByteArray FakeAudioHost::control(qint64 seq, const QByteArray& json) const
{
    Header h;
    h.kind = Kind::Control;
    h.session = session();
    h.seq = quint32(seq);
    h.format = Format(0);
    return StrmQt::audio::seal(h, json, key());
}

QByteArray FakeAudioHost::chirps(qint64 run, std::initializer_list<qint64> captureNs)
{
    QByteArray at;
    for (qint64 c : captureNs) {
        at += (at.isEmpty() ? "" : ",") + QByteArray("[\"") + QByteArray::number(c) + "\",0]";
    }
    return "{\"chirps\":{\"run\":" + QByteArray::number(run) + ",\"sigs\":[" + kAudibleChirp + "],\"at\":[" + at
            + "]}}";
}

QByteArray FakeAudioHost::cancelChirps(qint64 run)
{
    return "{\"chirps\":{\"run\":" + QByteArray::number(run) + ",\"cancel\":true}}";
}

void FakeAudioHost::send(const QByteArray& datagram)
{
    std::optional<sockaddr_in> peer;
    {
        std::lock_guard<std::mutex> lock(m_Lock);
        peer = m_Peer;
    }
    if (peer) {
        ::sendto(m_Fd, datagram.constData(), size_t(datagram.size()), 0, reinterpret_cast<const sockaddr*>(&*peer),
                 sizeof(*peer));
    }
}

void FakeAudioHost::send(const QList<QByteArray>& datagrams)
{
    for (const QByteArray& d : datagrams) {
        send(d);
    }
}

void FakeAudioHost::sendBlock(qint64 seq, qint64 captureNs, int base)
{
    send(block(seq, captureNs, base));
}
