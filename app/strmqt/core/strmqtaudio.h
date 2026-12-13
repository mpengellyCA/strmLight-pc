#pragma once

// StrmQt fork: the receiver for the StrmQt host's own sound (UDP 8340; see
// strmqt-protocol spec/audio-stream.md). It subscribes over HTTPS, keeps the
// session alive with hellos from the socket the sound arrives on (the host
// learns this player's address from them), reorders within a 128-block
// window, asks again (NACK) for what is missing while a resend can still be
// in time, decodes, conceals what never comes, mixes the host's calibration
// chirps, and hands blocks in seq order to a Sink. It takes the host's
// in-band controls (delay moves, chirps, the format it wants) and falls back
// to Moonlight's sound when the host's stops, asking again later.
//
// A port of Android's StrmQtAudio (58811a9d) without passthrough: the PC
// asks for PCM, FLAC and Opus only (audiosubscribe.h).
//
// Threads: one receive thread of its own, which waits on the socket with
// poll() and runs every Sink call; one subscribe thread for the blocking
// HTTPS. Everything public is safe from any thread.

#include "audiodecoder.h"
#include "audiopacket.h"
#include "audiosubscribe.h"
#include "chirpschedule.h"
#include "synctunables.h"

#include <QByteArray>
#include <QString>

#include <netinet/in.h>

#include <array>
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

namespace StrmQt {

class PlayTogether;
class SerialExecutor;

namespace audio {

// A UDP socket the sound arrives on: IPv4, any address, an ephemeral port.
class UdpSocket
{
public:
    static constexpr int kTimeout = -1;
    static constexpr int kError = -2;

    virtual ~UdpSocket() = default;
    // Waits up to timeoutMs for a datagram: its length, kTimeout, or kError
    // (error() says why). Returns kError at once once closed.
    virtual int receive(uint8_t* buf, int size, int timeoutMs) = 0;
    virtual void send(const QByteArray& datagram, const sockaddr_in& to) = 0;
    virtual QString error() const = 0;
    // Wakes a receive waiting on it; any thread.
    virtual void close() = 0;

    // The real one; nullptr when none can be had.
    static std::unique_ptr<UdpSocket> open();
};

// A subscribe's answer, made ready for the receive thread on the subscribe
// thread: the session, its decoder and the host's address.
struct Session
{
    Answer answer;
    std::unique_ptr<AudioDecoder> decoder;
    sockaddr_in address{};
};

class StrmQtAudio
{
public:
    // The host's sound, block by block, in seq order, on the receive thread.
    class Sink
    {
    public:
        virtual ~Sink() = default;
        // pcm: interleaved int32 at full scale, reused after the call.
        // arrivalHostNs: the host time the block's last fragment came;
        // kNoTime for a concealment, or while the host's clock is unknown.
        virtual void block(qint64 captureHostNs, const int32_t* pcm, int frames, int rate, int channels, int bits,
                           qint64 arrivalHostNs) = 0;
        // Blocks from captureHostNs on, `frames` long in all, never came: a
        // concealment's (handed over to block() just before), or blocks
        // only counted, long past their time.
        virtual void lost(qint64 captureHostNs, int frames) = 0;
        // Whether the writer is settling onto D: playing as soon as it can
        // while it joins, or easing onto the line. The delay it gives then is
        // about the sound's own arrival, so a block is concealed only once it
        // could have come (SyncTunables::joinConcealMarginMs).
        virtual bool settling() { return false; }
        // As lost(), for a block concealed (or only counted) while the
        // writer was settling: a join's, not the network's, kept out of the
        // hello's "lost".
        virtual void joinDiscarded(qint64 captureHostNs, int frames)
        {
            Q_UNUSED(captureHostNs);
            Q_UNUSED(frames);
        }
    };

    // The world it runs in; tests replace it.
    struct Env
    {
        // This player's monotonic clock, for every timeout here.
        std::function<qint64()> localNs;
        // The id of the host clock this player maps; unset while unknown.
        std::function<std::optional<qint64>()> hostClockId;
        // Where the host's delay moves go; null for nowhere.
        std::function<PlayTogether*()> together;
        std::function<SyncTunables()> tunables;
        // The longest the receive thread waits for a datagram before it turns anyway.
        int soTimeoutMs = 50;
        std::function<std::unique_ptr<AudioDecoder>(int format, int rate, int channels)> decoders;
        // Posts the request body and says what came of it; may block, may throw.
        std::function<Subscribed(const QByteArray& body, const Can& can)> subscriber;
        std::function<std::unique_ptr<UdpSocket>()> sockets;
        // After a receive error, this long before a new socket is opened.
        int reopenWaitMs = 1000;

        // The real world: the monotonic clock, no clock id, no PlayTogether,
        // default tunables, AudioDecoder, UdpSocket; the caller sets the
        // subscriber (subscriberFor) and what else it has.
        static Env defaults();
    };

    static constexpr qint64 kNoTime = std::numeric_limits<qint64>::min();
    static constexpr int kHelloMs = 1000;
    static constexpr int kGreetings = 3;
    static constexpr int kGreetEveryMs = 50;
    static constexpr int kSilenceMs = 2000;
    static constexpr int kRetryMs = 10000;
    static constexpr int kExpiryMs = 5000;
    static constexpr int kClockRetryMs = 2000;
    static constexpr int kWantEveryMs = 2000;
    static constexpr int kMaxSocketFailures = 5;
    static constexpr int kLogEveryMs = 10000;
    static constexpr int kNackWaitMs = 5;
    static constexpr int kNackAgainMs = 30;
    static constexpr int kNoDelayConcealMs = 40;
    // Blocks held for reordering and resends (a power of 2, for the slot
    // mask): 1.28 s of 10 ms blocks (Android 0.9.5-rc6).
    static constexpr int kWindow = 128;

    // The subscriber for a StrmQt at host:port (its pinned certificate and
    // this player's token): StrmQtClient::subscribeAudio on the subscribe
    // thread, the answer read by outcome().
    static std::function<Subscribed(const QByteArray&, const Can&)> subscriberFor(QString host, int port,
                                                                                  QString fingerprint, QString token);

    // Starts receiving the host's sound from `host` (the StrmQt the request
    // goes to; the UDP goes to its IPv4 address). format: auto, flac, opus or
    // pcm. hostNowNs: the host's clock now (kNoTime while unknown). delayNs:
    // how far behind capture blocks play (0 or less: as soon as they can).
    // nullptr when no UDP socket can be had.
    static std::unique_ptr<StrmQtAudio> start(QString host, Can can, QString format, Sink* sink,
                                              std::function<qint64()> hostNowNs, std::function<qint64()> delayNs,
                                              Env env);
    ~StrmQtAudio(); // stops

    StrmQtAudio(const StrmQtAudio&) = delete;
    StrmQtAudio& operator=(const StrmQtAudio&) = delete;

    // Runs `call` on the stream running now (for Settings), if any; its stop() waits for
    // the call to return, so the stream is not freed under it. False with none.
    static bool withCurrent(const std::function<void(StrmQtAudio&)>& call);

    // Nothing reaches the Sink once this returns.
    void stop();

    // Sessions taken up since start (exact on the receive thread).
    int sessions() const { return m_Sessions.load(); }
    // What this player takes, as the host was last asked.
    Can can() const;
    // Asks the host again at once with what this player takes now (the
    // output changed, or a sink would not open); nothing when it is what was
    // asked already. With keepStarting, starting() again until the new
    // session's first block.
    void resubscribe(const Can& can, bool keepStarting = false);
    // The output route changed: asked again only when the session playing
    // does not fit what it takes; else the next subscribe asks with it.
    void routeTakes(const Can& routed);
    // The host's sound is playing: a block came within the last 2 s.
    bool playing() const;
    // Neither played a block nor fallen back since start (or since a
    // resubscribe that kept starting).
    bool starting() const { return m_Starting.load(); }
    // "FLAC 24-bit 48 kHz from StrmQt[, heardAt]", or "Moonlight's sound (why)".
    QString status() const;
    // What the writer says of the rate the sound is heard at; empty for nothing.
    void setHeardAt(const QString& heardAt);
    // This player's format changed on the host: asked again at once.
    void formatChanged();

    // Test hooks.
    int ticks() const { return m_Ticks.load(); }
    int turnTimeoutMs() const { return m_TurnTimeoutMs.load(); }
    int chirpsPending() const;
    int clockMismatches() const { return m_ClockMismatches.load(); }
    int received() const { return m_Received.load(); }
    // Blocks of this session concealed or only counted while the writer was
    // settling (Sink::joinDiscarded); for tests.
    int joinDiscards() const { return m_JoinDiscards.load(); }
    // How long to wait for a datagram with untilNs to the next deadline:
    // rounded up, at least 1, at most capMs.
    static int turnTimeoutMs(qint64 untilNs, int capMs);
    static QString describe(const QString& formatName, int rate);
    // Ramps a block in from silence over its length, in place.
    static void rampIn(int32_t* pcm, int frames, int channels);

private:
    StrmQtAudio(QString host, Can can, QString format, Sink* sink, std::function<qint64()> hostNowNs,
                std::function<qint64()> delayNs, Env env, std::unique_ptr<UdpSocket> socket);

    struct Answered
    {
        std::unique_ptr<Session> session;
        QString why;
    };

    void subscribe();
    void run();
    bool reopen();
    void hellos(qint64 now);
    void turn(qint64 now);
    qint64 dueOf(qint64 seq, qint64 delay) const;
    qint64 untilDeadlineNs(qint64 delay, qint64 hostNow, qint64 leadNs, qint64 floorNs) const;
    bool onAnotherClock(const Session& s) const;
    void clockChanged(qint64 now);
    void install(std::unique_ptr<Session> s, qint64 now);
    void greet(qint64 now);
    void askAgain(qint64 now);
    void fallBack(const QString& why, qint64 now, qint64 retryAt);
    void dropSession();
    void send(Kind kind, qint64 seq, const QByteArray& plain);
    void hello(qint64 now);
    void handle(const uint8_t* buf, int len, qint64 now);
    void valid(qint64 now);
    void logLimited(int kind, const QString& line, qint64 now);
    void control(const QByteArray& json, qint64 now);
    int prepare(qint64 seq);
    bool audio(const Header& h, const QByteArray& part, qint64 now);
    void skipTo(qint64 seq);
    qint64 expected(qint64 seq) const;
    void advance(qint64 capture);
    void play(int i);
    void undecodable(qint64 capture);
    void conceal(qint64 capture);
    void deliver(qint64 delay, qint64 hostNow, qint64 leadNs, qint64 floorNs);
    bool expired(qint64 seq, qint64 delay, qint64 hostNow, qint64 marginNs, qint64 floorNs) const;
    void nack(qint64 now, qint64 delay, qint64 hostNow, qint64 marginNs, qint64 floorNs);
    // Whether the writer is settling onto D (Sink::settling).
    bool settling() const;
    // When seq, due at `due`, is concealed if it is not in: leadNs before its
    // due; with a floor (the writer settling), never before its capture plus
    // floorNs, while it could still be on its way.
    qint64 deadline(qint64 seq, qint64 due, qint64 leadNs, qint64 floorNs) const;
    // A block of the session is in, its last fragment at host time arrival.
    void arrived(qint64 capture, qint64 arrival);
    // Blocks from capture on never came: counted as lost, or as a join's while
    // the writer was settling.
    void lostBlocks(qint64 capture, int frames, int count, bool joining);
    void setStatus(const QString& status);
    QByteArray requestFor(const Can& can) const;

    const QString m_Host;
    const QString m_Format;
    Sink* const m_Sink;
    const std::function<qint64()> m_HostNowNs;
    const std::function<qint64()> m_DelayNs;
    Env m_Env;

    // Shared with other threads, under m_Lock.
    mutable std::mutex m_Lock;
    Can m_Can;
    QByteArray m_Request;
    QString m_Status = QStringLiteral("Moonlight's sound (asking StrmQt)");
    QString m_PlayingStatus;
    QString m_HeardAt;
    // The session taken up now, for routeTakes: its format, rate and channels.
    std::optional<Answer> m_LiveSession;
    std::shared_ptr<ChirpSchedule> m_Chirps = std::make_shared<ChirpSchedule>();

    std::atomic<bool> m_AskAgain{false};
    std::atomic<bool> m_StartAgain{false};
    std::atomic<bool> m_FormatAsk{false};
    std::atomic<bool> m_Stopped{false};
    std::atomic<bool> m_Active{false};
    std::atomic<bool> m_Starting{true};
    std::atomic<qint64> m_LastBlockNs{0};
    std::atomic<int> m_Ticks{0};
    std::atomic<int> m_Received{0};
    std::atomic<int> m_ClockMismatches{0};
    std::atomic<int> m_Sessions{0};
    std::atomic<int> m_TurnTimeoutMs;

    std::mutex m_SocketLock; // the socket's swap against stop()
    std::unique_ptr<UdpSocket> m_Socket;
    std::unique_ptr<SerialExecutor> m_Subscriber;
    std::thread m_Thread;

    // The receive thread's own.
    std::unique_ptr<Session> m_Session;
    // The subscribe in flight's answer, filled on the subscribe thread.
    std::shared_ptr<std::pair<std::mutex, std::optional<Answered>>> m_Pending;
    bool m_StaleAsk = false;
    qint64 m_WantAskedNs = kNoTime;
    bool m_Subscribing = false;
    QByteArray m_Asked;
    qint64 m_RetryAtNs = kNoTime;
    qint64 m_SubscribedNs = 0;
    qint64 m_LastValidNs = 0;
    qint64 m_LastAudioNs = 0;
    bool m_Silent = false;
    bool m_RampNext = false;
    bool m_RampOpus = false;
    int m_Undecodable = 0;
    int m_Faults = 0;
    std::array<qint64, 2> m_LoggedAtNs{kNoTime, kNoTime};
    qint64 m_LastHelloNs = 0;
    bool m_HelloNow = false;
    int m_GreetingsLeft = 0;
    qint64 m_GreetAtNs = 0;
    qint64 m_HelloSeq = 0;
    qint64 m_NackSeq = 0;
    qint64 m_LastControlSeq = -1;
    bool m_ChirpRunLogged = false;
    qint64 m_ChirpRunId = 0;
    qint64 m_Lost = 0;
    std::atomic<int> m_JoinDiscards{0};
    // How late after their capture the session's blocks are in (their last
    // fragment), as a peak that falls back slowly: while the writer settles,
    // no block is concealed before this and joinConcealMarginMs have passed.
    qint64 m_ArrivalLateNs = 0;
    qint64 m_Have = -1;
    // The next seq to deliver (-1 before the first block); highest is the furthest seq known.
    qint64 m_NextSeq = -1;
    qint64 m_Highest = 0;
    qint64 m_LastSeq = 0;
    qint64 m_LastCapture = 0;
    double m_BlockNs = 0;
    std::unique_ptr<Reassembler> m_Reassembler;
    std::array<qint64, kWindow> m_SlotSeq{};
    std::array<QByteArray, kWindow> m_Ready{};
    std::array<bool, kWindow> m_IsReady{};
    std::array<qint64, kWindow> m_SlotCapture{};
    std::array<qint64, kWindow> m_SlotArrival{};
    std::array<bool, kWindow> m_CaptureKnown{};
    std::array<qint64, kWindow> m_NackAfter{};
    std::array<qint64, kWindow> m_NackLast{};
    std::vector<int32_t> m_Pcm;
};

}

}
