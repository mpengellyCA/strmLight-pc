#include "strmqtaudio.h"

#include "delaymove.h"
#include "monotonic.h"
#include "pinnedhttp.h"
#include "playtogether.h"
#include "serialexecutor.h"

#include <QDebug>
#include <QJsonDocument>
#include <QJsonObject>

#include <arpa/inet.h>
#include <cxxabi.h>
#include <netdb.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstring>
#include <typeinfo>

namespace StrmQt::audio {

namespace {

constexpr qint64 kMs = 1'000'000;
constexpr qint64 kNoDue = std::numeric_limits<qint64>::min();
// No floor under the deadlines: the writer plays at D (deadline()).
constexpr qint64 kNoFloor = std::numeric_limits<qint64>::min();
// The arrival peak falls back by this share of its excess a block (m_ArrivalLateNs).
constexpr qint64 kArrivalFall = 32;

std::atomic<StrmQtAudio*> g_Current{nullptr};
// Held through a call by withCurrent() and while stop() clears g_Current.
std::mutex g_CurrentLock;

// seq - from as a signed 32-bit difference, so it holds across the wrap.
int diff(qint64 seq, qint64 from)
{
    return int(quint32(quint64(seq) - quint64(from)));
}

qint64 next(qint64 seq)
{
    return qint64(quint32(seq + 1));
}

int slot(qint64 seq)
{
    return int(seq & (StrmQtAudio::kWindow - 1));
}

QString typeName(const std::type_info& type)
{
    int status = 0;
    char* name = abi::__cxa_demangle(type.name(), nullptr, nullptr, &status);
    const QString out = QString::fromLatin1(status == 0 && name ? name : type.name());
    std::free(name);
    return out;
}

class PosixUdpSocket : public UdpSocket
{
public:
    PosixUdpSocket(int fd, int wake) : m_Fd(fd), m_Wake(wake) {}
    ~PosixUdpSocket() override
    {
        ::close(m_Fd);
        ::close(m_Wake);
    }

    int receive(uint8_t* buf, int size, int timeoutMs) override
    {
        if (m_Closed.load()) {
            m_Error = QStringLiteral("Socket closed");
            return kError;
        }
        pollfd fds[2] = {{m_Fd, POLLIN, 0}, {m_Wake, POLLIN, 0}};
        const int ready = ::poll(fds, 2, timeoutMs);
        if (m_Closed.load()) {
            m_Error = QStringLiteral("Socket closed");
            return kError;
        }
        if (ready == 0 || (ready < 0 && errno == EINTR)) {
            return kTimeout;
        }
        if (ready < 0) {
            m_Error = QString::fromLocal8Bit(std::strerror(errno));
            return kError;
        }
        const ssize_t n = ::recv(m_Fd, buf, size_t(size), MSG_DONTWAIT);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
                return kTimeout;
            }
            m_Error = QString::fromLocal8Bit(std::strerror(errno));
            return kError;
        }
        return int(n);
    }

    void send(const QByteArray& datagram, const sockaddr_in& to) override
    {
        if (::sendto(m_Fd, datagram.constData(), size_t(datagram.size()), 0, reinterpret_cast<const sockaddr*>(&to),
                     sizeof(to))
            < 0) {
            qWarning() << "StrmQt sound: send:" << std::strerror(errno);
        }
    }

    QString error() const override { return m_Error; }

    void close() override
    {
        m_Closed = true;
        const uint64_t one = 1;
        (void)!::write(m_Wake, &one, sizeof(one));
    }

private:
    int m_Fd;
    int m_Wake;
    std::atomic<bool> m_Closed{false};
    QString m_Error;
};

// The host's IPv4 address, as the UDP goes to it (the host binds IPv4 only).
std::optional<sockaddr_in> resolve(const QString& host, quint16 port)
{
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    addrinfo* found = nullptr;
    if (::getaddrinfo(host.toUtf8().constData(), nullptr, &hints, &found) != 0 || !found) {
        return std::nullopt;
    }
    sockaddr_in out = *reinterpret_cast<const sockaddr_in*>(found->ai_addr);
    ::freeaddrinfo(found);
    out.sin_port = htons(port);
    return out;
}

} // namespace

std::unique_ptr<UdpSocket> UdpSocket::open()
{
    const int fd = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return nullptr;
    }
    sockaddr_in any{};
    any.sin_family = AF_INET;
    any.sin_addr.s_addr = htonl(INADDR_ANY);
    const int wake = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (wake < 0 || ::bind(fd, reinterpret_cast<const sockaddr*>(&any), sizeof(any)) < 0) {
        ::close(fd);
        if (wake >= 0) {
            ::close(wake);
        }
        return nullptr;
    }
    return std::make_unique<PosixUdpSocket>(fd, wake);
}

StrmQtAudio::Env StrmQtAudio::Env::defaults()
{
    Env env;
    env.localNs = [] { return nowNs(); };
    env.hostClockId = [] { return std::optional<qint64>(); };
    env.together = [] { return static_cast<PlayTogether*>(nullptr); };
    env.tunables = [] { return SyncTunables(); };
    env.decoders = [](int format, int rate, int channels) { return AudioDecoder::create(format, rate, channels); };
    env.sockets = [] { return UdpSocket::open(); };
    return env;
}

std::function<Subscribed(const QByteArray&, const Can&)> StrmQtAudio::subscriberFor(QString host, int port,
                                                                                    QString fingerprint, QString token)
{
    // Made on the subscribe thread, its only user, at the first subscribe.
    auto http = std::make_shared<std::unique_ptr<PinnedHttp>>();
    return [=](const QByteArray& body, const Can& can) {
        if (!*http) {
            *http = std::make_unique<PinnedHttp>(host, quint16(port), fingerprint);
        }
        return outcome(StrmQtClient::subscribeAudio(**http, token, body), can);
    };
}

std::unique_ptr<StrmQtAudio> StrmQtAudio::start(QString host, Can can, QString format, Sink* sink,
                                                std::function<qint64()> hostNowNs, std::function<qint64()> delayNs,
                                                Env env)
{
    std::unique_ptr<UdpSocket> socket = env.sockets();
    if (!socket) {
        qWarning() << "StrmQt sound: no UDP socket";
        return nullptr;
    }
    std::unique_ptr<StrmQtAudio> audio(new StrmQtAudio(std::move(host), std::move(can), std::move(format), sink,
                                                       std::move(hostNowNs), std::move(delayNs), std::move(env),
                                                       std::move(socket)));
    audio->m_Thread = std::thread([a = audio.get()] { a->run(); });
    {
        std::lock_guard<std::mutex> lock(g_CurrentLock);
        g_Current = audio.get();
    }
    return audio;
}

StrmQtAudio::StrmQtAudio(QString host, Can can, QString format, Sink* sink, std::function<qint64()> hostNowNs,
                         std::function<qint64()> delayNs, Env env, std::unique_ptr<UdpSocket> socket)
    : m_Host(std::move(host)), m_Format(format.isEmpty() ? QStringLiteral("auto") : std::move(format)), m_Sink(sink),
      m_HostNowNs(std::move(hostNowNs)), m_DelayNs(std::move(delayNs)), m_Env(std::move(env)), m_Can(std::move(can)),
      m_TurnTimeoutMs(m_Env.soTimeoutMs), m_Socket(std::move(socket)),
      m_Subscriber(std::make_unique<SerialExecutor>("StrmQt sound subscribe"))
{
    m_Request = requestFor(m_Can);
    m_SlotSeq.fill(-1);
}

StrmQtAudio::~StrmQtAudio()
{
    stop();
}

bool StrmQtAudio::withCurrent(const std::function<void(StrmQtAudio&)>& call)
{
    std::lock_guard<std::mutex> lock(g_CurrentLock);
    StrmQtAudio* running = g_Current.load();
    if (!running) {
        return false;
    }
    call(*running);
    return true;
}

void StrmQtAudio::stop()
{
    {
        // A call in progress through withCurrent() is let finish first.
        std::lock_guard<std::mutex> lock(g_CurrentLock);
        StrmQtAudio* self = this;
        g_Current.compare_exchange_strong(self, nullptr);
    }
    m_Stopped = true;
    {
        std::lock_guard<std::mutex> lock(m_SocketLock);
        if (m_Socket) {
            m_Socket->close();
        }
    }
    m_Subscriber->shutdown();
    if (m_Thread.joinable() && m_Thread.get_id() != std::this_thread::get_id()) {
        m_Thread.join();
    }
}

QByteArray StrmQtAudio::requestFor(const Can& can) const
{
    return request(can, m_Format);
}

Can StrmQtAudio::can() const
{
    std::lock_guard<std::mutex> lock(m_Lock);
    return m_Can;
}

void StrmQtAudio::resubscribe(const Can& can, bool keepStarting)
{
    std::lock_guard<std::mutex> lock(m_Lock);
    if (!differs(m_Can, can)) {
        return;
    }
    m_Can = can;
    m_Request = requestFor(can);
    if (keepStarting) {
        m_StartAgain = true;
    }
    m_AskAgain = true;
}

void StrmQtAudio::routeTakes(const Can& routed)
{
    {
        std::lock_guard<std::mutex> lock(m_Lock);
        if (!differs(m_Can, routed)) {
            return;
        }
        const std::optional<Answer>& s = m_LiveSession;
        if (s && fits(routed, s->formatName, s->rate, s->channels)) {
            qInfo().noquote() << "StrmQt sound: the output takes"
                              << QJsonDocument(routed.toJson()).toJson(QJsonDocument::Compact) << "now;"
                              << s->formatName << "at" << s->rate << "Hz plays on there";
            m_Can = routed;
            m_Request = requestFor(routed);
            return;
        }
    }
    resubscribe(routed);
}

bool StrmQtAudio::playing() const
{
    return m_Active.load() && m_Env.localNs() - m_LastBlockNs.load() <= kSilenceMs * kMs;
}

QString StrmQtAudio::status() const
{
    const bool isPlaying = playing();
    std::lock_guard<std::mutex> lock(m_Lock);
    if (!isPlaying) {
        return m_Status;
    }
    return m_HeardAt.isEmpty() ? m_PlayingStatus : m_PlayingStatus + ", " + m_HeardAt;
}

void StrmQtAudio::setHeardAt(const QString& heardAt)
{
    std::lock_guard<std::mutex> lock(m_Lock);
    m_HeardAt = heardAt;
}

void StrmQtAudio::formatChanged()
{
    m_FormatAsk = true;
    m_AskAgain = true;
}

int StrmQtAudio::chirpsPending() const
{
    std::lock_guard<std::mutex> lock(m_Lock);
    return m_Chirps->pending();
}

int StrmQtAudio::turnTimeoutMs(qint64 untilNs, int capMs)
{
    if (untilNs <= 0) {
        return 1;
    }
    const qint64 ms = untilNs / kMs + (untilNs % kMs != 0 ? 1 : 0);
    return int(std::max<qint64>(1, std::min<qint64>(capMs, ms)));
}

QString StrmQtAudio::describe(const QString& formatName, int rate)
{
    const QString khz = rate % 1000 == 0 ? QString::number(rate / 1000) : QString::number(rate / 1000.0, 'f', 1);
    const QString kind = formatName == "opus" ? QStringLiteral("Opus")
                                              : family(formatName) + " " + formatName.right(2) + "-bit";
    return kind + " " + khz + " kHz from StrmQt";
}

void StrmQtAudio::rampIn(int32_t* pcm, int frames, int channels)
{
    for (int f = 0; f < frames; f++) {
        for (int c = 0; c < channels; c++) {
            const int k = f * channels + c;
            pcm[k] = int32_t(qint64(pcm[k]) * (f + 1) / frames);
        }
    }
}

void StrmQtAudio::setStatus(const QString& status)
{
    std::lock_guard<std::mutex> lock(m_Lock);
    m_Status = status;
}

// The subscribe, on its own thread

void StrmQtAudio::subscribe()
{
    m_Subscribing = true;
    QByteArray body;
    Can can;
    {
        std::lock_guard<std::mutex> lock(m_Lock);
        body = m_Request;
        can = m_Can;
    }
    m_Asked = body;
    // Nothing of this object is touched from the subscribe thread: it may outlive it.
    auto subscriber = m_Env.subscriber;
    auto decoders = m_Env.decoders;
    const QString host = m_Host;
    auto slot = std::make_shared<std::pair<std::mutex, std::optional<Answered>>>();
    m_Pending = slot;
    const bool posted = m_Subscriber->post([=] {
        Answered result;
        try {
            Subscribed s = subscriber(body, can);
            if (!s.answer) {
                result.why = s.why;
            } else if (const auto address = resolve(host, s.answer->port); !address) {
                result.why = QStringLiteral("StrmQt did not answer");
            } else {
                std::unique_ptr<AudioDecoder> decoder;
                try {
                    decoder = decoders(int(s.answer->format), s.answer->rate, s.answer->channels);
                } catch (const std::exception& e) {
                    qWarning() << "StrmQt sound: no decoder:" << e.what();
                }
                if (!decoder) {
                    result.why = family(s.answer->formatName) + " not available on this PC";
                } else {
                    result.session = std::make_unique<Session>();
                    result.session->answer = *s.answer;
                    result.session->decoder = std::move(decoder);
                    result.session->address = *address;
                }
            }
        } catch (const std::exception& e) {
            // A bug here must not leave this player never asking again: a failed subscribe,
            // tried again as one.
            qWarning() << "StrmQt sound: subscribe:" << e.what();
            result.why = QStringLiteral("StrmQt's answer was not understood");
        } catch (...) {
            qWarning() << "StrmQt sound: subscribe failed";
            result.why = QStringLiteral("StrmQt's answer was not understood");
        }
        std::lock_guard<std::mutex> lock(slot->first);
        slot->second = std::move(result);
    });
    if (!posted) {
        m_Subscribing = false; // stopped
    }
}

// The receive thread

void StrmQtAudio::run()
{
    std::vector<uint8_t> buf(size_t(kMaxDatagram + 1));
    int failures = 0;
    while (!m_Stopped.load()) {
        UdpSocket* socket;
        {
            std::lock_guard<std::mutex> lock(m_SocketLock);
            socket = m_Socket.get();
        }
        const int n = socket->receive(buf.data(), int(buf.size()), m_TurnTimeoutMs.load());
        bool got = false;
        if (n >= 0) {
            got = true;
            failures = 0;
        } else if (n == UdpSocket::kTimeout) {
            failures = 0; // a turn without a packet: the timeouts below still run
        } else {
            if (m_Stopped.load()) {
                return;
            }
            if (++failures >= kMaxSocketFailures) {
                qWarning().noquote() << "StrmQt sound:" << socket->error() << "," << failures << "in a row: given up";
                m_Active = false;
                m_Starting = false;
                setStatus("Moonlight's sound (StrmQt's sound stopped: " + socket->error() + ")");
                return;
            }
            // A network change can end a socket: a new one, a second on, and the stream goes on.
            qWarning().noquote() << "StrmQt sound:" << socket->error() << "; a new socket (" << failures << "in a row)";
            reopen();
        }
        const qint64 now = m_Env.localNs();
        try {
            if (got && m_Session) {
                handle(buf.data(), n, now);
            }
            turn(now);
        } catch (const std::exception& e) {
            // A decoder, a Sink or a parse gone wrong must not take the app down: Moonlight's sound plays.
            m_Faults++;
            logLimited(1, QString("StrmQt sound: fault %1: %2").arg(m_Faults).arg(e.what()), now);
            fallBack("fault in StrmQt's sound: " + typeName(typeid(e))
                             + (m_Faults > 1 ? QString(", %1 so far").arg(m_Faults) : QString()),
                     now, now + kRetryMs * kMs);
        }
        m_Ticks++;
    }
}

bool StrmQtAudio::reopen()
{
    std::this_thread::sleep_for(std::chrono::milliseconds(m_Env.reopenWaitMs));
    if (m_Stopped.load()) {
        return false;
    }
    std::unique_ptr<UdpSocket> fresh = m_Env.sockets();
    if (!fresh) {
        qWarning() << "StrmQt sound: no new UDP socket";
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(m_SocketLock);
        if (m_Stopped.load()) {
            fresh->close(); // stop() closed the old one as this one came
        }
        m_Socket = std::move(fresh);
    }
    m_HelloNow = true;
    return true;
}

void StrmQtAudio::hellos(qint64 now)
{
    if (m_HelloNow) {
        m_HelloNow = false;
        greet(now);
    } else if (m_GreetingsLeft > 0 && now - m_GreetAtNs >= 0) {
        m_GreetingsLeft--;
        m_GreetAtNs = now + kGreetEveryMs * kMs;
        hello(now);
    } else if (now - m_LastHelloNs >= kHelloMs * kMs) {
        hello(now);
    }
}

void StrmQtAudio::turn(qint64 now)
{
    // A turn at least this often, sooner when a concealment is due sooner (below).
    m_TurnTimeoutMs = m_Env.soTimeoutMs;
    if (m_AskAgain.exchange(false)) {
        askAgain(now);
    }
    std::optional<Answered> result;
    if (m_Pending) {
        std::lock_guard<std::mutex> lock(m_Pending->first);
        if (m_Pending->second) {
            result = std::move(m_Pending->second);
            m_Pending->second.reset();
        }
    }
    if (result) {
        m_Pending.reset();
        m_Subscribing = false;
        QByteArray current;
        {
            std::lock_guard<std::mutex> lock(m_Lock);
            current = m_Request;
        }
        if (m_StaleAsk || m_Asked != current) {
            m_StaleAsk = false;
            // Asked with what this player took before: asked again with what it takes now.
            m_RetryAtNs = now;
        } else if (result->session) {
            if (onAnotherClock(*result->session)) {
                // Checked before its first hello: a hello is what keeps the session on the host.
                clockChanged(now);
            } else {
                install(std::move(result->session), now);
            }
        } else {
            fallBack(result->why, now, now + kRetryMs * kMs);
        }
    }
    if (!m_Session) {
        if (!m_Subscribing && (m_RetryAtNs == kNoTime || now >= m_RetryAtNs)) {
            subscribe();
        }
        return;
    }
    if (onAnotherClock(*m_Session)) {
        clockChanged(now);
        return;
    }
    if (now - m_LastAudioNs >= kExpiryMs * kMs) {
        // The host has let the session go by now (or never hears this player): a new one, at most every 10 s.
        fallBack("no sound from StrmQt for 5 s", now, std::max(now, m_SubscribedNs + kRetryMs * kMs));
        return;
    }
    if (now - m_LastAudioNs > kSilenceMs * kMs && !m_Silent) {
        // Moonlight's sound for now, but the session and its hellos are kept: a Wi-Fi stall
        // resumes on the next packet. Controls do not count: a host that sends them but no sound
        // is silent all the same.
        m_Silent = true;
        m_Active = false;
        m_Starting = false;
        setStatus("Moonlight's sound (no sound from StrmQt for 2 s)");
        qInfo().noquote() << "StrmQt sound: no sound from StrmQt for 2 s"
                          << (now - m_LastValidNs <= kSilenceMs * kMs
                                      ? "; its controls still come, so the host is there but sends no sound"
                                      : "");
    }
    hellos(now);
    const SyncTunables t = m_Env.tunables();
    const qint64 delay = m_DelayNs();
    const qint64 hostNow = m_HostNowNs();
    // The writer's lead before a block's due (aheadMs): a gap is asked for until nackMarginMs
    // before it, and concealed concealGuardMs before it.
    const qint64 writerLead = qint64(t.aheadMs) * kMs;
    const qint64 leadNs = writerLead + qint64(t.concealGuardMs) * kMs;
    // While the writer settles, the delay it gives is about the sound's own arrival, and a
    // deadline by it alone falls before a block could be in: not before it could have come.
    const qint64 floorNs = settling() ? m_ArrivalLateNs + qint64(t.joinConcealMarginMs) * kMs : kNoFloor;
    deliver(delay, hostNow, leadNs, floorNs);
    if (!m_Session) {
        return; // stopped, or the Sink's block fell back
    }
    nack(now, delay, hostNow, writerLead + qint64(t.nackMarginMs) * kMs, floorNs);
    m_TurnTimeoutMs = turnTimeoutMs(untilDeadlineNs(delay, hostNow, leadNs, floorNs), m_Env.soTimeoutMs);
}

qint64 StrmQtAudio::dueOf(qint64 seq, qint64 delay) const
{
    return delay > 0 ? expected(seq) + delay : kNoDue;
}

qint64 StrmQtAudio::untilDeadlineNs(qint64 delay, qint64 hostNow, qint64 leadNs, qint64 floorNs) const
{
    if (hostNow == kNoTime || m_NextSeq < 0 || diff(m_NextSeq, m_Have) > kWindow) {
        return std::numeric_limits<qint64>::max();
    }
    const qint64 due = dueOf(m_NextSeq, delay);
    return due != kNoDue ? deadline(m_NextSeq, due, leadNs, floorNs) - hostNow : std::numeric_limits<qint64>::max();
}

bool StrmQtAudio::settling() const
{
    // Every session is decoded here and played by the writer (the PC has no
    // compressed or passthrough player of its own).
    return m_Session && m_Sink->settling();
}

qint64 StrmQtAudio::deadline(qint64 seq, qint64 due, qint64 leadNs, qint64 floorNs) const
{
    const qint64 at = due - leadNs;
    return floorNs == kNoFloor ? at : std::max(at, expected(seq) + floorNs);
}

void StrmQtAudio::arrived(qint64 capture, qint64 arrival)
{
    if (arrival == kNoTime) {
        return;
    }
    const qint64 late = std::max<qint64>(0, arrival - capture);
    m_ArrivalLateNs = late >= m_ArrivalLateNs ? late : m_ArrivalLateNs - (m_ArrivalLateNs - late) / kArrivalFall;
}

void StrmQtAudio::lostBlocks(qint64 capture, int frames, int count, bool joining)
{
    if (joining) {
        m_JoinDiscards += count;
        m_Sink->joinDiscarded(capture, frames);
    }
    else {
        m_Lost += count;
        m_Sink->lost(capture, frames);
    }
}

bool StrmQtAudio::onAnotherClock(const Session& s) const
{
    const std::optional<qint64> clock = m_Env.hostClockId();
    return s.answer.clockId && clock && quint64(*clock) != *s.answer.clockId;
}

void StrmQtAudio::clockChanged(qint64 now)
{
    const qint64 waitMs = m_ClockMismatches.load() == 0 ? kClockRetryMs : kRetryMs;
    m_ClockMismatches++;
    fallBack("host clock changed", now, now + waitMs * kMs);
}

void StrmQtAudio::install(std::unique_ptr<Session> s, qint64 now)
{
    m_ClockMismatches = 0;
    {
        // Before sessions grows: a reader that sees the new session sees its empty schedule.
        std::lock_guard<std::mutex> lock(m_Lock);
        m_Chirps = std::make_shared<ChirpSchedule>();
        m_LiveSession = s->answer;
        m_PlayingStatus = describe(s->answer.formatName, s->answer.rate);
        m_Status = QStringLiteral("Moonlight's sound (waiting for StrmQt's sound)");
    }
    m_ChirpRunLogged = false;
    m_Sessions++;
    m_Session = std::move(s);
    const Answer& a = m_Session->answer;
    m_Reassembler = std::make_unique<Reassembler>();
    m_SlotSeq.fill(-1);
    for (QByteArray& r : m_Ready) {
        r.clear();
    }
    m_IsReady.fill(false);
    m_Pcm.assign(size_t(AudioDecoder::kMaxFrames * a.channels), 0);
    m_BlockNs = a.blockFrames * 1e9 / a.rate;
    m_HelloSeq = 0;
    m_NackSeq = 0;
    m_LastControlSeq = -1;
    m_Lost = 0;
    m_JoinDiscards = 0;
    m_ArrivalLateNs = 0;
    m_Have = -1;
    m_NextSeq = -1;
    m_Received = 0;
    m_SubscribedNs = now;
    m_LastValidNs = now;
    m_LastAudioNs = now;
    m_Silent = false;
    m_RampNext = false;
    m_RampOpus = false;
    m_Undecodable = 0;
    m_Active = false;
    qInfo().noquote() << "StrmQt sound: session" << a.session << "," << a.formatName << a.rate << "Hz"
                      << a.channels << "channels";
    greet(now);
}

void StrmQtAudio::greet(qint64 now)
{
    // A single lost hello would leave the host without this player's address for a second.
    hello(now);
    m_GreetingsLeft = kGreetings - 1;
    m_GreetAtNs = now + kGreetEveryMs * kMs;
}

void StrmQtAudio::askAgain(qint64 now)
{
    qInfo().noquote() << "StrmQt sound: asking again with"
                      << QJsonDocument(can().toJson()).toJson(QJsonDocument::Compact);
    if (m_FormatAsk.exchange(false)) {
        m_StaleAsk = m_Subscribing;
    }
    if (m_StartAgain.exchange(false)) {
        // Before active goes false: the writer, back on Moonlight's sound, finds it starting.
        m_Starting = true;
    }
    if (m_Session) {
        dropSession();
        m_Active = false;
        setStatus("Moonlight's sound (asking StrmQt again for what this PC takes)");
    }
    m_RetryAtNs = now;
}

void StrmQtAudio::dropSession()
{
    m_Session.reset();
    std::lock_guard<std::mutex> lock(m_Lock);
    m_LiveSession.reset();
}

void StrmQtAudio::fallBack(const QString& why, qint64 now, qint64 retryAt)
{
    Q_UNUSED(now);
    dropSession();
    m_Active = false;
    m_Starting = false;
    setStatus("Moonlight's sound (" + why + ")");
    m_RetryAtNs = retryAt;
    qInfo().noquote() << "StrmQt sound: Moonlight's sound (" + why + ")";
}

void StrmQtAudio::send(Kind kind, qint64 seq, const QByteArray& plain)
{
    Header h;
    h.kind = kind;
    h.session = m_Session->answer.session;
    h.seq = quint32(seq);
    h.format = Format(0);
    const QByteArray d = seal(h, plain, m_Session->answer.key);
    if (d.isEmpty()) {
        return;
    }
    std::lock_guard<std::mutex> lock(m_SocketLock);
    m_Socket->send(d, m_Session->address);
}

void StrmQtAudio::hello(qint64 now)
{
    m_LastHelloNs = now;
    send(Kind::Hello, m_HelloSeq++,
         "{\"have\":" + QByteArray::number(m_Have) + ",\"lost\":" + QByteArray::number(m_Lost) + "}");
}

void StrmQtAudio::handle(const uint8_t* buf, int len, qint64 now)
{
    if (m_Stopped.load()) {
        return;
    }
    const auto o = open(QByteArrayView(buf, len), m_Session->answer.key);
    if (!o || o->first.session != m_Session->answer.session) {
        return;
    }
    const Header& h = o->first;
    if (h.kind == Kind::Control) {
        if (m_LastControlSeq >= 0 && qint64(h.seq) <= m_LastControlSeq) {
            return; // a replay, or older than the move already taken
        }
        m_LastControlSeq = h.seq;
        valid(now);
        control(o->second, now);
    } else if (h.kind == Kind::Audio && h.format == m_Session->answer.format && audio(h, o->second, now)) {
        // Only audio still to be played counts: a replay cannot keep a dead session from falling back.
        valid(now);
        m_LastAudioNs = now;
        m_Silent = false;
    }
}

void StrmQtAudio::valid(qint64 now)
{
    m_LastValidNs = now;
    m_Received++;
    m_GreetingsLeft = 0; // the host hears this player: no more greeting
}

void StrmQtAudio::logLimited(int kind, const QString& line, qint64 now)
{
    if (m_LoggedAtNs[size_t(kind)] == kNoTime || now - m_LoggedAtNs[size_t(kind)] >= kLogEveryMs * kMs) {
        m_LoggedAtNs[size_t(kind)] = now;
        qWarning().noquote() << line;
    }
}

namespace {

// "flac", "opus" or "pcm" for a session's format.
QString familyOf(const QString& format)
{
    return format.startsWith("flac") ? QStringLiteral("flac") : format == "opus" ? format : QStringLiteral("pcm");
}

} // namespace

void StrmQtAudio::control(const QByteArray& json, qint64 now)
{
    const QJsonObject c = QJsonDocument::fromJson(json).object();
    std::optional<DelayMove> move, prev;
    if (c.value("move").isObject()) {
        move = DelayMove::fromJson(c.value("move").toObject());
    }
    if (c.value("prev").isObject()) {
        prev = DelayMove::fromJson(c.value("prev").toObject());
    }
    PlayTogether* together = m_Env.together ? m_Env.together() : nullptr;
    if (move && together) {
        together->setMoveFromStream(move, prev);
    }
    // The host's instant/synced switches (rc6); a move without a mode: the
    // host runs no modes now.
    std::optional<ModeSwitch> mode, prevMode;
    if (c.value("mode").isObject()) {
        mode = ModeSwitch::fromJson(c.value("mode").toObject());
    }
    if (c.value("prevMode").isObject()) {
        prevMode = ModeSwitch::fromJson(c.value("prevMode").toObject());
    }
    if (together) {
        if (mode) {
            together->setModeFromStream(mode, prevMode);
        }
        else if (move) {
            together->clearModes();
        }
    }
    // The host's calibration chirps, held in the host's time.
    if (c.value("chirps").isObject()) {
        const QJsonObject m = c.value("chirps").toObject();
        m_Chirps->control(m, m_HostNowNs());
        const QJsonValue run = m.value("run");
        if (run.isDouble() && m.value("cancel") != QJsonValue(true)
            && (!m_ChirpRunLogged || qint64(run.toDouble()) != m_ChirpRunId)) {
            m_ChirpRunLogged = true;
            m_ChirpRunId = qint64(run.toDouble());
            qInfo().noquote() << QString("StrmQt calibration: run %1, %2 chirps").arg(m_ChirpRunId).arg(m_Chirps->pending());
        }
    }
    // The host's effective format for this player: another family than this session's is asked
    // for again, at most every kWantEveryMs. Anything else it says (auto, unknown) is not a format.
    const QJsonValue want = c.value("want");
    if (want.isString() && m_Session) {
        const QString w = want.toString().toLower();
        const bool known = w == "flac" || w == "opus" || w == "pcm";
        if (known && w != familyOf(m_Session->answer.formatName)
            && (m_WantAskedNs == kNoTime || now - m_WantAskedNs >= kWantEveryMs * kMs)) {
            m_WantAskedNs = now;
            qInfo().noquote() << "StrmQt sound: the host wants" << w << ", this session is"
                              << m_Session->answer.formatName;
            m_FormatAsk = true;
            m_AskAgain = true;
        }
    }
}

int StrmQtAudio::prepare(qint64 seq)
{
    const int i = slot(seq);
    if (m_SlotSeq[size_t(i)] != seq) {
        m_SlotSeq[size_t(i)] = seq;
        m_Ready[size_t(i)].clear();
        m_IsReady[size_t(i)] = false;
        m_CaptureKnown[size_t(i)] = false;
        m_NackAfter[size_t(i)] = 0;
        m_NackLast[size_t(i)] = 0;
    }
    return i;
}

bool StrmQtAudio::audio(const Header& h, const QByteArray& part, qint64 now)
{
    const qint64 seq = h.seq;
    if (m_NextSeq < 0) {
        m_NextSeq = seq;
        m_Highest = seq;
        m_LastSeq = qint64(quint32(seq - 1));
        m_LastCapture = h.captureNs - std::llround(m_BlockNs);
    }
    if (m_Have < 0 || diff(seq, m_Have) > 0) {
        m_Have = seq;
    }
    const int ahead = diff(seq, m_NextSeq);
    if (ahead < 0) {
        return false;
    }
    if (ahead >= kWindow) {
        skipTo(seq);
    }
    if (diff(seq, m_Highest) > 0) {
        // Everything before it that is not in yet is missing now: asked for 5 ms on.
        for (qint64 s = diff(m_Highest, m_NextSeq) >= 0 ? m_Highest : m_NextSeq; diff(seq, s) > 0; s = next(s)) {
            const int i = prepare(s);
            if (!m_IsReady[size_t(i)] && m_NackAfter[size_t(i)] == 0) {
                m_NackAfter[size_t(i)] = now + kNackWaitMs * kMs;
            }
        }
        m_Highest = seq;
    }
    const int i = prepare(seq);
    m_SlotCapture[size_t(i)] = h.captureNs;
    m_CaptureKnown[size_t(i)] = true;
    if (std::optional<QByteArray> joined = m_Reassembler->add(h, part)) {
        m_Ready[size_t(i)] = std::move(*joined);
        m_IsReady[size_t(i)] = true;
        m_SlotArrival[size_t(i)] = m_HostNowNs();
        arrived(h.captureNs, m_SlotArrival[size_t(i)]);
    }
    return true;
}

void StrmQtAudio::skipTo(qint64 seq)
{
    // A whole window past what is still to be delivered (a long gap): what is in is played, the
    // rest only counted. With a due to go by, the window before seq is kept, where a resend or a
    // timely concealment can still fill it; as soon as it can, it goes straight to seq.
    const int keep = dueOf(m_NextSeq, m_DelayNs()) != kNoDue ? kWindow - 1 : 0;
    const bool joining = settling();
    for (int n = 0; n < kWindow && diff(seq, m_NextSeq) > keep && m_Session; n++) {
        const int i = slot(m_NextSeq);
        if (m_SlotSeq[size_t(i)] == m_NextSeq && m_IsReady[size_t(i)]) {
            play(i);
        } else {
            const qint64 capture = expected(m_NextSeq);
            m_RampNext = true;
            m_RampOpus = true;
            lostBlocks(capture, m_Session->answer.blockFrames, 1, joining);
            advance(capture);
        }
    }
    const int rest = diff(seq, m_NextSeq) - keep;
    if (rest > 0 && m_Session) {
        // None of these came, and the window holds nothing of them: one count for them all.
        const qint64 capture = expected(m_NextSeq);
        m_RampNext = true;
        m_RampOpus = true;
        lostBlocks(capture,
                   int(std::min<qint64>(qint64(rest) * m_Session->answer.blockFrames, std::numeric_limits<int>::max())),
                   rest, joining);
        m_NextSeq = qint64(quint32(m_NextSeq + rest - 1));
        advance(capture + std::llround((rest - 1) * m_BlockNs));
    }
}

qint64 StrmQtAudio::expected(qint64 seq) const
{
    const int i = slot(seq);
    if (m_SlotSeq[size_t(i)] == seq && m_CaptureKnown[size_t(i)]) {
        return m_SlotCapture[size_t(i)];
    }
    return m_LastCapture + std::llround(diff(seq, m_LastSeq) * m_BlockNs);
}

void StrmQtAudio::advance(qint64 capture)
{
    const int i = slot(m_NextSeq);
    if (m_SlotSeq[size_t(i)] == m_NextSeq) {
        m_SlotSeq[size_t(i)] = -1;
        m_Ready[size_t(i)].clear();
        m_IsReady[size_t(i)] = false;
    }
    m_LastSeq = m_NextSeq;
    m_LastCapture = capture;
    m_NextSeq = next(m_NextSeq);
    if (diff(m_Highest, m_NextSeq) < 0) {
        m_Highest = m_LastSeq;
    }
    m_Reassembler->forget(quint32(m_NextSeq));
}

void StrmQtAudio::play(int i)
{
    const qint64 capture = m_SlotCapture[size_t(i)];
    const QByteArray& payload = m_Ready[size_t(i)];
    const Answer& a = m_Session->answer;
    int frames;
    try {
        frames = m_Session->decoder->decode(reinterpret_cast<const uint8_t*>(payload.constData()), int(payload.size()),
                                            m_Pcm.data(), int(m_Pcm.size()));
    } catch (const std::exception& e) {
        logLimited(0, QString("StrmQt sound: %1 decoder: %2").arg(a.formatName, e.what()), m_Env.localNs());
        frames = -1;
    }
    if (frames < 0) {
        undecodable(capture);
        return;
    }
    if (m_RampNext && (a.format != Format::Opus || m_RampOpus)) {
        rampIn(m_Pcm.data(), frames, a.channels);
    }
    m_RampNext = false;
    m_RampOpus = false;
    // After the ramp, so a chirp is never ramped: it is heard at its own level from its first sample.
    m_Chirps->mix(capture, m_Pcm.data(), int(m_Pcm.size()), frames, a.rate, a.channels);
    m_LastBlockNs = m_Env.localNs();
    m_Active = true;
    m_Starting = false;
    const qint64 arrival = m_SlotArrival[size_t(i)];
    m_Sink->block(capture, m_Pcm.data(), frames, a.rate, a.channels, m_Session->decoder->bits(), arrival);
    advance(capture);
}

void StrmQtAudio::undecodable(qint64 capture)
{
    m_Undecodable++;
    {
        std::lock_guard<std::mutex> lock(m_Lock);
        m_PlayingStatus = describe(m_Session->answer.formatName, m_Session->answer.rate)
                + QString(", %1 %2 undecodable").arg(m_Undecodable).arg(m_Undecodable == 1 ? "block" : "blocks");
    }
    conceal(capture);
}

void StrmQtAudio::conceal(qint64 capture)
{
    const Answer& a = m_Session->answer;
    int frames;
    try {
        frames = m_Session->decoder->conceal(a.blockFrames, m_Pcm.data(), int(m_Pcm.size()));
    } catch (const std::exception& e) {
        logLimited(0, QString("StrmQt sound: %1 concealment: %2").arg(a.formatName, e.what()), m_Env.localNs());
        frames = std::min<int>(a.blockFrames, int(m_Pcm.size()) / a.channels);
        std::fill(m_Pcm.begin(), m_Pcm.begin() + frames * a.channels, 0);
        m_RampOpus = true; // silence, not Opus's own concealment: what follows is ramped in
    }
    m_RampNext = true;
    if (frames > 0) {
        // A chirp is in the concealment too: the capture time it is timed by still passes.
        m_Chirps->mix(capture, m_Pcm.data(), int(m_Pcm.size()), frames, a.rate, a.channels);
        m_Sink->block(capture, m_Pcm.data(), frames, a.rate, a.channels, m_Session->decoder->bits(), kNoTime);
    }
    // Settling, it waited until the block could have come (deliver): a join's, not the network's.
    lostBlocks(capture, a.blockFrames, 1, settling());
    advance(capture);
}

void StrmQtAudio::deliver(qint64 delay, qint64 hostNow, qint64 leadNs, qint64 floorNs)
{
    // A block not in is concealed at its due (capture + delay) less leadNs, the writer's lead and
    // a guard, so the concealment is in before the writer needs it; with no due to go by, once a
    // block 40 ms after it is in.
    while (m_Session && m_NextSeq >= 0 && !m_Stopped.load()) {
        const int i = slot(m_NextSeq);
        if (m_SlotSeq[size_t(i)] == m_NextSeq && m_IsReady[size_t(i)]) {
            play(i);
            continue;
        }
        const qint64 capture = expected(m_NextSeq);
        const qint64 due = dueOf(m_NextSeq, delay);
        const int top = slot(m_Highest);
        // A stall is faded over too, for at most a window past the last block in.
        const bool late = due != kNoDue
                ? hostNow != kNoTime && hostNow >= deadline(m_NextSeq, due, leadNs, floorNs)
                          && diff(m_NextSeq, m_Have) <= kWindow
                : diff(m_Highest, m_NextSeq) > 0 && m_SlotSeq[size_t(top)] == m_Highest && m_CaptureKnown[size_t(top)]
                        && m_SlotCapture[size_t(top)] - capture >= kNoDelayConcealMs * kMs;
        if (!late) {
            return;
        }
        conceal(capture);
    }
}

bool StrmQtAudio::expired(qint64 seq, qint64 delay, qint64 hostNow, qint64 marginNs, qint64 floorNs) const
{
    const qint64 due = dueOf(seq, delay);
    return due != kNoDue && hostNow != kNoTime && hostNow >= deadline(seq, due, marginNs, floorNs);
}

void StrmQtAudio::nack(qint64 now, qint64 delay, qint64 hostNow, qint64 marginNs, qint64 floorNs)
{
    if (m_NextSeq < 0) {
        return;
    }
    QList<QPair<quint32, quint16>> pairs;
    for (qint64 s = m_NextSeq; diff(m_Highest, s) > 0; s = next(s)) {
        const int i = slot(s);
        if (m_SlotSeq[size_t(i)] != s || m_IsReady[size_t(i)] || m_NackAfter[size_t(i)] == 0
            || now < m_NackAfter[size_t(i)]
            || (m_NackLast[size_t(i)] != 0 && now - m_NackLast[size_t(i)] < kNackAgainMs * kMs)
            || expired(s, delay, hostNow, marginNs, floorNs)) {
            continue;
        }
        const quint16 mask = m_Reassembler->missing(quint32(s));
        m_NackLast[size_t(i)] = now;
        pairs.append({quint32(s), mask != 0 ? mask : kAllFragments});
        if (pairs.size() == kMaxNackPairs) {
            send(Kind::Nack, m_NackSeq++, nackPayload(pairs));
            pairs.clear();
        }
    }
    if (!pairs.isEmpty()) {
        send(Kind::Nack, m_NackSeq++, nackPayload(pairs));
    }
}

}
