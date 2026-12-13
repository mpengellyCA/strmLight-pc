#include "audiodecoder.h"
#include "audiosubscribe.h"
#include "certpin.h"
#include "chirp.h"
#include "fakeaudiohost.h"
#include "fakestrmqt.h"
#include "hostsettings.h"
#include "flacvectors.h"
#include "playtogether.h"
#include "strmqtaudio.h"
#include "testcert.h"

#include <QElapsedTimer>
#include <QJsonDocument>
#include <QTest>
#include <QThread>

#include <atomic>
#include <cmath>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <vector>

using namespace StrmQt;
using namespace StrmQt::audio;

// StrmQtAudio against the fake host on 127.0.0.1: the HTTPS subscribe is
// real, the sound is real UDP, and every timeout runs on an injected clock,
// so nothing here waits for it. Ported from Android's StrmQtAudioTest
// (58811a9d) under the same names, without passthrough; the status strings
// say "this PC".

namespace {

constexpr qint64 kMs = 1'000'000;
constexpr qint64 kT0 = 100'000 * kMs;
constexpr qint64 kUnset = std::numeric_limits<qint64>::min();

qint64 capture(qint64 seq)
{
    return kT0 + seq * 10 * kMs;
}

bool waitUntil(const std::function<bool()>& condition)
{
    QElapsedTimer timer;
    timer.start();
    while (!condition()) {
        if (timer.elapsed() > 5000) {
            return false;
        }
        QThread::msleep(1);
    }
    return true;
}

struct Event
{
    QString kind; // "block" or "lost"
    qint64 capture = 0;
    std::vector<int32_t> pcm;
    int frames = 0, rate = 0, channels = 0, bits = 0;
    qint64 arrival = 0;
};

class RecordingSink : public StrmQtAudio::Sink
{
public:
    std::mutex lock;
    std::vector<Event> events;
    // The next block throws, once.
    std::atomic<bool> throws{false};

    void block(qint64 captureHostNs, const int32_t* pcm, int frames, int rate, int channels, int bits,
               qint64 arrivalHostNs) override
    {
        if (throws.exchange(false)) {
            throw std::logic_error("the Sink broke");
        }
        std::lock_guard<std::mutex> l(lock);
        events.push_back({"block", captureHostNs, std::vector<int32_t>(pcm, pcm + frames * channels), frames, rate,
                          channels, bits, arrivalHostNs});
    }

    void lost(qint64 captureHostNs, int frames) override
    {
        std::lock_guard<std::mutex> l(lock);
        events.push_back({"lost", captureHostNs, {}, frames, 0, 0, 0, 0});
    }

    // The writer is settling onto D (as soon as it can, or easing onto the line).
    std::atomic<bool> settles{false};
    bool settling() override { return settles.load(); }

    void joinDiscarded(qint64 captureHostNs, int frames) override
    {
        std::lock_guard<std::mutex> l(lock);
        events.push_back({"joinDiscard", captureHostNs, {}, frames, 0, 0, 0, 0});
    }
};

// A decoder that throws on its second block.
class Breaks : public AudioDecoder
{
public:
    explicit Breaks(std::unique_ptr<AudioDecoder> real)
        : AudioDecoder(real->bits(), real->rate(), real->channels()), m_Real(std::move(real))
    {
    }
    int decode(const uint8_t* payload, int len, int32_t* out, int outLen) override
    {
        if (++m_Decodes == 2) {
            throw std::out_of_range("a decoder bug");
        }
        return m_Real->decode(payload, len, out, outLen);
    }
    int conceal(int frames, int32_t* out, int outLen) override { return m_Real->conceal(frames, out, outLen); }

private:
    std::unique_ptr<AudioDecoder> m_Real;
    int m_Decodes = 0;
};

// A socket whose receive fails, as a network change can make it, while `failures` > 0.
class Flaky : public UdpSocket
{
public:
    Flaky(std::unique_ptr<UdpSocket> real, std::shared_ptr<std::atomic<int>> failures)
        : m_Real(std::move(real)), m_Failures(std::move(failures))
    {
    }
    int receive(uint8_t* buf, int size, int timeoutMs) override
    {
        int n = m_Failures->load();
        while (n > 0 && !m_Failures->compare_exchange_weak(n, n - 1)) {
        }
        if (n > 0) {
            m_Error = "Network is unreachable";
            return kError;
        }
        const int got = m_Real->receive(buf, size, timeoutMs);
        if (got == kError) {
            m_Error = m_Real->error();
        }
        return got;
    }
    void send(const QByteArray& d, const sockaddr_in& to) override { m_Real->send(d, to); }
    QString error() const override { return m_Error; }
    void close() override { m_Real->close(); }

private:
    std::unique_ptr<UdpSocket> m_Real;
    std::shared_ptr<std::atomic<int>> m_Failures;
    QString m_Error;
};

Can makeCan(std::set<QString> formats, std::set<int> rates, int channels)
{
    Can c;
    c.formats = std::move(formats);
    c.rates = std::move(rates);
    c.maxChannels = channels;
    return c;
}

QByteArray want(const QString& format)
{
    return "{\"move\":{\"fromMs\":0,\"toMs\":0,\"atHostNs\":0},\"want\":\"" + format.toUtf8() + "\"}";
}

const QByteArray kMove300 = "{\"move\":{\"fromMs\":0,\"toMs\":300,\"atHostNs\":5000000000,\"ratePct\":2.0},"
                            "\"prev\":{\"fromMs\":0,\"toMs\":0,\"atHostNs\":0}}";
const QByteArray kMove500 = "{\"move\":{\"fromMs\":300,\"toMs\":500,\"atHostNs\":6000000000,\"ratePct\":2.0},"
                            "\"prev\":{\"fromMs\":0,\"toMs\":300,\"atHostNs\":5000000000,\"ratePct\":2.0}}";

// What the audible chirp at atNs adds to frame j of a block captured at b, at 48 kHz, as a 32-bit sample.
qint64 chirpAt(qint64 b, qint64 atNs, int j)
{
    return std::llround(StrmQt::chirpAt(ChirpSpec(), double(b - atNs) / 1e9 + j / 48000.0) * 2147483648.0);
}

// The frames of a 10 ms block captured at b the chirp at atNs adds to.
int chirpFrames(qint64 b, qint64 atNs)
{
    int n = 0;
    for (int f = 0; f < 480; f++) {
        n += chirpAt(b, atNs, f) != 0 ? 1 : 0;
    }
    return n;
}

// A block of the fake host's pcm16 from `base`, as it is decoded: frame f is (base + f) << 16 in every channel.
std::vector<int32_t> sent(int base, int channels)
{
    std::vector<int32_t> pcm(size_t(480 * channels));
    for (int f = 0; f < 480; f++) {
        for (int c = 0; c < channels; c++) {
            pcm[size_t(f * channels + c)] = (base + f) << 16;
        }
    }
    return pcm;
}

// -1 when `got` is not `base` with the chirp at atNs added in every channel
// but `lfe` (-1: none), to within 1; else the frames it adds to. `why` says
// where it is not.
int chirped(QString* why, const std::vector<int32_t>& got, const std::vector<int32_t>& base, int channels, qint64 b,
            qint64 atNs, int lfe)
{
    if (got.size() != base.size()) {
        *why = QString("%1 samples, not %2").arg(got.size()).arg(base.size());
        return -1;
    }
    int added = 0;
    for (int f = 0; f < int(got.size()) / channels; f++) {
        const qint64 add = chirpAt(b, atNs, f);
        added += add != 0 ? 1 : 0;
        for (int c = 0; c < channels; c++) {
            const qint64 expected = qint64(base[size_t(f * channels + c)]) + (c == lfe ? 0 : add);
            const qint64 is = got[size_t(f * channels + c)];
            if (std::llabs(is - expected) > 1) {
                *why = QString("frame %1, channel %2 is %3, not %4").arg(f).arg(c).arg(is).arg(expected);
                return -1;
            }
        }
    }
    return added;
}

} // namespace

#define AWAIT(what, cond) QVERIFY2(waitUntil([&]() { return bool(cond); }), "timed out waiting for " what)
// Lets the receive thread run at least one whole turn at the current time.
#define SETTLE()                                                                                                   \
    do {                                                                                                           \
        const int ticks_ = m_Audio->ticks();                                                                       \
        AWAIT("the receive thread", m_Audio->ticks() >= ticks_ + 2);                                               \
    } while (0)
#define ADVANCE(ms)                                                                                                \
    do {                                                                                                           \
        *m_Now += qint64(ms) * kMs;                                                                                \
        SETTLE();                                                                                                  \
    } while (0)
#define RECEIVED(n)                                                                                                \
    do {                                                                                                           \
        const int n_ = (n);                                                                                        \
        AWAIT("the datagrams", m_Audio->received() >= n_);                                                         \
        SETTLE();                                                                                                  \
    } while (0)
#define HELLO(var)                                                                                                 \
    const std::optional<FakeAudioHost::Got> var##Got_ = m_Host->hello();                                           \
    QVERIFY2(var##Got_, "no hello");                                                                               \
    const FakeAudioHost::Got& var = *var##Got_
#define NACK(var)                                                                                                  \
    const std::optional<FakeAudioHost::Got> var##Got_ = m_Host->nack();                                            \
    QVERIFY2(var##Got_, "no nack");                                                                                \
    const FakeAudioHost::Got& var = *var##Got_
// Waits for a hello of a session other than `first`.
#define HELLO_NOT_OF(var, first)                                                                                   \
    std::optional<FakeAudioHost::Got> var##Got_;                                                                   \
    do {                                                                                                           \
        var##Got_ = m_Host->hello();                                                                               \
    } while (var##Got_ && qint64(var##Got_->header.session) == qint64(first));                                    \
    QVERIFY2(var##Got_, "no hello of a new session");                                                              \
    const FakeAudioHost::Got& var = *var##Got_
#define HELLO_OF_LATEST()                                                                                          \
    do {                                                                                                           \
        std::optional<FakeAudioHost::Got> got_;                                                                    \
        do {                                                                                                       \
            got_ = m_Host->hello();                                                                                \
        } while (got_ && got_->header.session != m_Host->session());                                               \
        QVERIFY2(got_, "no hello of the latest session");                                                          \
    } while (0)
#define CONTROL_TAKEN(seq, json)                                                                                   \
    do {                                                                                                           \
        const int before_ = m_Audio->received();                                                                   \
        m_Host->send(m_Host->control((seq), (json)));                                                              \
        AWAIT("the control", m_Audio->received() > before_);                                                       \
        SETTLE();                                                                                                  \
    } while (0)
#define CHIRPED(what, got, base, channels, b, at, lfe, check)                                                      \
    do {                                                                                                           \
        QString why_;                                                                                              \
        const int added = chirped(&why_, (got), (base), (channels), (b), (at), (lfe));                             \
        QVERIFY2(added >= 0, qPrintable(QString(what) + ": " + why_));                                             \
        check;                                                                                                     \
    } while (0)

class StrmQtAudioTest : public QObject
{
    Q_OBJECT

    TestIdentity m_Identity;
    std::unique_ptr<FakeStrmQt> m_Server;
    std::unique_ptr<FakeAudioHost> m_Host;
    QString m_Token, m_Fingerprint;
    std::shared_ptr<std::atomic<qint64>> m_Now, m_Delay, m_HostClockId;
    std::unique_ptr<PlayTogether> m_Together;
    RecordingSink m_Sink;
    StrmQtAudio::Env m_Env;
    std::unique_ptr<StrmQtAudio> m_Audio;

    void start()
    {
        startWith(makeCan({"pcm16", "opus"}, {48000, 44100}, 3), [n = m_Now] { return n->load(); });
    }

    void startWith(const Can& can, std::function<qint64()> hostNow)
    {
        m_Audio = StrmQtAudio::start("127.0.0.1", can, "auto", &m_Sink, std::move(hostNow),
                                     [d = m_Delay] { return d->load(); }, m_Env);
        QVERIFY(m_Audio);
    }

    std::vector<Event> events()
    {
        std::lock_guard<std::mutex> l(m_Sink.lock);
        return m_Sink.events;
    }

    int blocks()
    {
        int n = 0;
        for (const Event& e : events()) {
            n += e.kind == "block" ? 1 : 0;
        }
        return n;
    }

    // The first sample of every block delivered, as the 16-bit value it was sent as.
    QList<int> firstSamples()
    {
        QList<int> out;
        for (const Event& e : events()) {
            if (e.kind == "block") {
                out.append(e.pcm[0] >> 16);
            }
        }
        return out;
    }

    // The samples of the block delivered for capture b (the last, if more than one); empty for none.
    std::vector<int32_t> pcmAt(qint64 b)
    {
        std::vector<int32_t> got;
        for (const Event& e : events()) {
            if (e.kind == "block" && e.capture == b) {
                got = e.pcm;
            }
        }
        return got;
    }

    std::optional<Event> lastBlock()
    {
        const std::vector<Event> got = events();
        for (auto it = got.rbegin(); it != got.rend(); ++it) {
            if (it->kind == "block") {
                return *it;
            }
        }
        return std::nullopt;
    }

    QString status() const { return m_Audio->status(); }
    int bodies() const { return int(m_Server->audioBodies().size()); }

    void answerFromHost()
    {
        m_Server->setAudioHost([h = m_Host.get()] { return h->subscribe(); });
    }

private slots:
    void initTestCase() { m_Identity = TestIdentity::make("StrmQt"); }

    void init()
    {
        m_Server = std::make_unique<FakeStrmQt>(m_Identity);
        m_Host = std::make_unique<FakeAudioHost>();
        answerFromHost();
        m_Token = m_Server->pairDevice();
        m_Fingerprint = CertPin::fetch("127.0.0.1", m_Server->port(), 2000);
        m_Now = std::make_shared<std::atomic<qint64>>(kT0);
        m_Delay = std::make_shared<std::atomic<qint64>>(0);
        m_HostClockId = std::make_shared<std::atomic<qint64>>(kUnset);
        auto now = m_Now;
        m_Together = std::make_unique<PlayTogether>(
                "127.0.0.1", m_Server->port(), m_Fingerprint, m_Token, [] { return 0; }, [now] { return now->load(); });
        {
            std::lock_guard<std::mutex> l(m_Sink.lock);
            m_Sink.events.clear();
        }
        m_Sink.throws = false;
        m_Sink.settles = false;
        m_Env = StrmQtAudio::Env::defaults();
        m_Env.localNs = [now] { return now->load(); };
        m_Env.hostClockId = [c = m_HostClockId]() -> std::optional<qint64> {
            const qint64 v = c->load();
            return v == kUnset ? std::nullopt : std::optional<qint64>(v);
        };
        m_Env.together = [t = m_Together.get()] { return t; };
        m_Env.tunables = [] { return SyncTunables::defaults(); };
        m_Env.soTimeoutMs = 5;
        m_Env.subscriber = StrmQtAudio::subscriberFor("127.0.0.1", m_Server->port(), m_Fingerprint, m_Token);
    }

    void cleanup()
    {
        m_Audio.reset();
        m_Together.reset();
        m_Host.reset();
        m_Server.reset();
    }

    void subscribesAndPlays()
    {
        start();
        HELLO(first);
        QCOMPARE(int(first.header.seq), 0);
        QCOMPARE(first.header.session, m_Host->session());
        QCOMPARE(first.json.value("have").toDouble(), -1.0);
        QCOMPARE(first.json.value("lost").toDouble(), 0.0);
        QCOMPARE(m_Server->audioBodies().value(0),
                 QString("{\"can\":{\"formats\":[\"opus\",\"pcm16\"],\"rates\":[44100,48000],\"channels\":3,"
                         "\"chirp\":1},\"format\":\"auto\"}"));
        QVERIFY(!m_Audio->playing());

        for (int s = 0; s < 5; s++) {
            m_Host->sendBlock(s, capture(s), s * 100);
        }
        AWAIT("five blocks", blocks() == 5);
        const std::vector<Event> got = events();
        for (int s = 0; s < 5; s++) {
            const Event& e = got[size_t(s)];
            QCOMPARE(e.kind, QString("block"));
            QCOMPARE(e.capture, capture(s));
            QCOMPARE(e.frames, 480);
            QCOMPARE(e.rate, 48000);
            QCOMPARE(e.channels, 2);
            QCOMPARE(e.bits, 16);
            QCOMPARE(e.pcm[0], (s * 100) << 16);
            QCOMPARE(e.pcm[479 * 2 + 1], (s * 100 + 479) << 16);
        }
        QVERIFY(m_Audio->playing());
        QCOMPARE(status(), QString("PCM 16-bit 48 kHz from StrmQt"));

        // A hello every second, numbered on, saying how far it got.
        *m_Now += 1000 * kMs;
        HELLO(second);
        QCOMPARE(int(second.header.seq), 1);
        QCOMPARE(second.json.value("have").toDouble(), 4.0);

        // Any packet keeps it playing for 2 s more.
        ADVANCE(999);
        QVERIFY(m_Audio->playing());
        m_Host->sendBlock(5, capture(5), 500);
        RECEIVED(12);
        ADVANCE(1999);
        QVERIFY(m_Audio->playing());
        ADVANCE(2);
        QVERIFY(!m_Audio->playing());
        QCOMPARE(status(), QString("Moonlight's sound (no sound from StrmQt for 2 s)"));
    }

    void threeHellosGreetANewSession()
    {
        // One lost hello would leave the host with no peer for a second: three, 50 ms apart.
        start();
        {
            HELLO(h);
            QCOMPARE(int(h.header.seq), 0);
        }
        QVERIFY(!m_Host->hello(20));
        ADVANCE(50);
        {
            HELLO(h);
            QCOMPARE(int(h.header.seq), 1);
        }
        ADVANCE(49);
        QVERIFY(!m_Host->hello(20));
        ADVANCE(1);
        {
            HELLO(h);
            QCOMPARE(int(h.header.seq), 2);
        }
        // Then once a second, as ever.
        ADVANCE(999);
        QVERIFY(!m_Host->hello(20));
        ADVANCE(1);
        HELLO(h);
        QCOMPARE(int(h.header.seq), 3);
    }

    void theHellosStopOnceTheHostIsHeard()
    {
        start();
        HELLO(h);
        QCOMPARE(int(h.header.seq), 0);
        m_Host->sendBlock(0, capture(0), 0);
        AWAIT("a block", blocks() == 1);
        ADVANCE(50);
        ADVANCE(50);
        QVERIFY(!m_Host->hello(20));
    }

    void theStatusSaysTheRateThisTvPlaysAt()
    {
        start();
        HELLO(h);
        // Said before the sound plays: kept for when it does.
        m_Audio->setHeardAt("the output at 44.1 kHz, likely resampled");
        m_Host->sendBlock(0, capture(0), 0);
        AWAIT("a block", blocks() == 1);
        QCOMPARE(status(), QString("PCM 16-bit 48 kHz from StrmQt, the output at 44.1 kHz, likely resampled"));
        m_Audio->setHeardAt("the output at 48 kHz");
        QCOMPARE(status(), QString("PCM 16-bit 48 kHz from StrmQt, the output at 48 kHz"));
        // Not while Moonlight's sound plays.
        *m_Now += 2001 * kMs;
        AWAIT("the fallback", status() == "Moonlight's sound (no sound from StrmQt for 2 s)");
    }

    void aNewCanIsAskedForAgainAtOnce()
    {
        start();
        HELLO(firstHello);
        const qint64 first = firstHello.header.session;
        m_Host->sendBlock(0, capture(0), 0);
        AWAIT("a block", blocks() == 1);
        QVERIFY(m_Audio->playing());
        // The output changed (or a sink would not open): what this PC takes now.
        const Can stereo = makeCan({"pcm16"}, {48000}, 2);
        m_Audio->resubscribe(stereo);
        AWAIT("the new subscribe", bodies() == 2);
        AWAIT("the new session", m_Audio->sessions() == 2);
        // A route change after the host's sound played does not hold the player again.
        QVERIFY(!m_Audio->starting());
        QCOMPARE(m_Server->audioBodies().value(1),
                 QString("{\"can\":{\"formats\":[\"pcm16\"],\"rates\":[48000],\"channels\":2,\"chirp\":1},"
                         "\"format\":\"auto\"}"));
        QVERIFY(m_Audio->can() == stereo);
        HELLO_NOT_OF(h, first);
        QCOMPARE(qint64(h.header.session), first + 1);
        m_Host->sendBlock(0, m_Now->load(), 0);
        AWAIT("a block of the new session", blocks() == 2);
        QVERIFY(m_Audio->playing());
        // Asked again for the same: nothing to do.
        m_Audio->resubscribe(stereo);
        ADVANCE(1);
        ADVANCE(1);
        QCOMPARE(bodies(), 2);
    }

    void aRouteThatStillTakesTheSessionIsNotAskedAgainFor()
    {
        start();
        HELLO(firstHello);
        const qint64 first = firstHello.header.session;
        m_Host->sendBlock(0, capture(0), 0);
        AWAIT("a block", blocks() == 1);
        // The PCM 16-bit 48 kHz stereo session plays on the new route too: it plays on, and the
        // next subscribe asks with what the route takes now.
        const Can bt = makeCan({"pcm16", "opus"}, {48000, 44100}, 2);
        m_Audio->routeTakes(bt);
        ADVANCE(1);
        ADVANCE(1);
        QCOMPARE(bodies(), 1);
        QCOMPARE(m_Audio->sessions(), 1);
        QVERIFY(m_Audio->can() == bt);
        m_Host->sendBlock(1, capture(1), 100);
        AWAIT("the next block", blocks() == 2);
        QVERIFY(m_Audio->playing());
        // A route that does not take 48 kHz: asked again at once.
        m_Host->setFormat("pcm16", 44100, 2, 441);
        m_Audio->routeTakes(makeCan(bt.formats, {44100}, 2));
        AWAIT("the new subscribe", bodies() == 2);
        QCOMPARE(m_Server->audioBodies().value(1),
                 QString("{\"can\":{\"formats\":[\"opus\",\"pcm16\"],\"rates\":[44100],\"channels\":2,\"chirp\":1},"
                         "\"format\":\"auto\"}"));
        AWAIT("the new session", m_Audio->sessions() == 2);
        HELLO_NOT_OF(h, first);
    }

    void aRouteChangeWithNoSessionAsksAgainAtOnce()
    {
        // Refused (the host sends 2.1, the route took stereo): a route that may take it asks now.
        m_Server->setAudioAnswer("{\"format\":\"none\",\"why\":\"this TV plays 2 channels; the host sends 3\"}");
        start();
        AWAIT("the refusal", status().startsWith("Moonlight's sound (this TV plays 2"));
        m_Server->setAudioAnswer(QByteArray());
        m_Audio->routeTakes(makeCan({"pcm16"}, {48000}, 3));
        AWAIT("the new subscribe", bodies() == 2);
    }

    void aFloatTrackRefusedAfterTheFirstBlockIsStartingAgainUntilTheNewSoundPlays()
    {
        start();
        HELLO(firstHello);
        const qint64 first = firstHello.header.session;
        m_Host->sendBlock(0, capture(0), 0);
        AWAIT("a block", blocks() == 1);
        QVERIFY(!m_Audio->starting());
        // The sink could not open for that block and has played none of the host's: asked
        // again, and a joiner is held for it again.
        m_Audio->resubscribe(makeCan({"pcm16", "pcm24"}, {48000}, 2), true);
        AWAIT("the new session", m_Audio->sessions() == 2);
        QVERIFY(m_Audio->starting());
        QVERIFY(!m_Audio->playing());
        HELLO_NOT_OF(h, first);
        m_Host->sendBlock(0, m_Now->load(), 0);
        AWAIT("a block of the new session", blocks() == 2);
        QVERIFY(!m_Audio->starting());
        QVERIFY(m_Audio->playing());
    }

    void askingAgainBeforeTheFirstBlockKeepsItStarting()
    {
        start();
        HELLO(h);
        m_Audio->resubscribe(makeCan({"pcm16"}, {48000}, 2));
        AWAIT("the new subscribe", bodies() == 2);
        AWAIT("the new session", m_Audio->sessions() == 2);
        // A joiner stays held for the host's sound: it has not fallen back.
        QVERIFY(m_Audio->starting());
        QCOMPARE(status(), QString("Moonlight's sound (waiting for StrmQt's sound)"));
    }

    void itIsStartingUntilTheHostsSoundPlaysOrFallsBack()
    {
        start();
        QVERIFY(m_Audio->starting());
        HELLO(h);
        QVERIFY(m_Audio->starting());
        m_Host->sendBlock(0, capture(0), 0);
        AWAIT("a block", blocks() == 1);
        QVERIFY(!m_Audio->starting());
        // Not starting again after a stall: a player that played is not held for the next session.
        *m_Now += 2001 * kMs;
        AWAIT("the fallback", status() == "Moonlight's sound (no sound from StrmQt for 2 s)");
        QVERIFY(!m_Audio->starting());
    }

    void anOldHostIsNotStartingOnceItAnswers()
    {
        m_Server->setAudioHost(nullptr);
        start();
        AWAIT("the 404", status() == "Moonlight's sound (StrmQt is older)");
        QVERIFY(!m_Audio->starting());
    }

    void controlsWithNoSoundFallBackAfter2s()
    {
        // A host whose capture delivers nothing still sends its controls: they keep the session,
        // but only sound keeps the host's sound playing, so a joiner is held 2 s, not 5.
        start();
        HELLO(h);
        for (int k = 0; k < 4; k++) {
            *m_Now = kT0 + (500 + k * 500) * kMs;
            m_Host->send(m_Host->control(k, kMove300));
            RECEIVED(k + 1);
        }
        QVERIFY(m_Audio->starting());
        QCOMPARE(status(), QString("Moonlight's sound (waiting for StrmQt's sound)"));
        *m_Now = kT0 + 2001 * kMs;
        AWAIT("the fallback", status() == "Moonlight's sound (no sound from StrmQt for 2 s)");
        QVERIFY(!m_Audio->starting());
        // The session and its hellos are kept for the sound to come.
        m_Host->sendBlock(0, m_Now->load(), 0);
        AWAIT("a block", blocks() == 1);
        QVERIFY(m_Audio->playing());
        QCOMPARE(bodies(), 1);
    }

    void silenceAfterSubscribingEndsTheStart()
    {
        start();
        HELLO(h);
        *m_Now += 2001 * kMs;
        AWAIT("the fallback", status() == "Moonlight's sound (no sound from StrmQt for 2 s)");
        QVERIFY(!m_Audio->starting());
    }

    void reordersAndAsksForWhatIsMissing()
    {
        *m_Delay = 500 * kMs;
        start();
        HELLO(h);
        m_Host->sendBlock(0, capture(0), 0);
        m_Host->sendBlock(2, capture(2), 200);
        m_Host->sendBlock(3, capture(3), 300);
        const QList<QByteArray> four = m_Host->block(4, capture(4), 400);
        QCOMPARE(four.size(), 2);
        m_Host->send(four[0]);
        RECEIVED(7);
        QCOMPARE(firstSamples(), QList<int>{0});
        // A later block has come, but the gap is not asked for until 5 ms after it.
        QVERIFY(!m_Host->nack(20));

        ADVANCE(6);
        {
            NACK(n);
            QCOMPARE(int(n.header.seq), 0);
            QCOMPARE(n.pairs.size(), 1);
            QCOMPARE(n.pairs[0], (QPair<quint32, quint16>(1, 0x7fff)));
        }

        // Not again within 30 ms; block 4's missing half once a later block is in, 5 ms on.
        ADVANCE(10);
        QVERIFY(!m_Host->nack(20));
        m_Host->sendBlock(5, capture(5), 500);
        RECEIVED(9);
        ADVANCE(6);
        {
            NACK(n);
            QCOMPARE(int(n.header.seq), 1);
            QCOMPARE(n.pairs.size(), 1);
            QCOMPARE(n.pairs[0], (QPair<quint32, quint16>(4, 0b10)));
        }
        ADVANCE(14); // 30 ms after block 1 was first asked for; 14 after block 4 was
        {
            NACK(n);
            QCOMPARE(n.pairs.size(), 1);
            QCOMPARE(n.pairs[0], (QPair<quint32, quint16>(1, 0x7fff)));
        }

        // The resend fills the gap; everything comes out in order, nothing lost.
        m_Host->sendBlock(1, capture(1), 100);
        m_Host->send(four[1]);
        AWAIT("six blocks", blocks() == 6);
        const QList<int> six{0, 100, 200, 300, 400, 500};
        QCOMPARE(firstSamples(), six);
        for (const Event& e : events()) {
            QCOMPARE(e.kind, QString("block"));
        }

        // What was played already is never played again, nor taken as a sign of life.
        m_Host->sendBlock(2, capture(2), 200);
        m_Host->sendBlock(6, capture(6), 600);
        AWAIT("seven blocks", blocks() == 7);
        const QList<int> seven{0, 100, 200, 300, 400, 500, 600};
        QCOMPARE(firstSamples(), seven);
        QCOMPARE(m_Audio->received(), 14);
    }

    void aBlockThatNeverComesIsFadedOver()
    {
        // aheadMs 60, nackMarginMs 20, concealGuardMs 10: ask until capture + 20 ms, conceal at + 30.
        *m_Delay = 100 * kMs;
        start();
        HELLO(h);
        m_Host->sendBlock(0, capture(0), 0);
        m_Host->sendBlock(2, capture(2), 200);
        RECEIVED(4);
        ADVANCE(6);
        {
            NACK(n);
            QCOMPARE(n.pairs[0], (QPair<quint32, quint16>(1, 0x7fff)));
        }
        // 30 ms on, but past capture + delay - aheadMs - nackMarginMs: not asked again.
        *m_Now = capture(1) + 21 * kMs;
        SETTLE();
        *m_Now = capture(1) + 29 * kMs;
        SETTLE();
        QVERIFY(!m_Host->nack(20));
        QCOMPARE(blocks(), 1);

        *m_Now = capture(1) + 30 * kMs;
        AWAIT("the concealed block", blocks() == 3);
        std::vector<Event> got = events();
        QCOMPARE(int(got.size()), 4);
        QCOMPARE(got[1].kind, QString("block"));
        QCOMPARE(got[1].capture, capture(1));
        QCOMPARE(got[1].frames, 480);
        QCOMPARE(got[2].kind, QString("lost"));
        QCOMPARE(got[2].capture, capture(1));
        QCOMPARE(got[2].frames, 480);
        QCOMPARE(got[3].capture, capture(2));
        // A fade from where block 0 ended down to silence: no step, no click.
        const int last = 479 << 16;
        const std::vector<int32_t>& faded = got[1].pcm;
        QVERIFY(std::abs(faded[0] - last) <= last / 480 + 1);
        for (int i = 1; i < 480; i++) {
            QVERIFY(faded[size_t(i * 2)] <= faded[size_t((i - 1) * 2)]);
        }
        QCOMPARE(faded[479 * 2], 0);
        // And the next block comes back the same way: from near silence up to the real sound.
        const std::vector<int32_t>& back = got[3].pcm;
        QVERIFY(back[0] >= 0 && back[0] <= (200 << 16) / 480 + 1);
        for (int i = 1; i < 480; i++) {
            QVERIFY(back[size_t(i * 2)] > back[size_t((i - 1) * 2)]);
        }
        QCOMPARE(back[479 * 2], 679 << 16);
        QCOMPARE(back[479 * 2], back[479 * 2 + 1]);

        // With a delay, a block that is not in by its time is faded over even with nothing after it yet.
        *m_Now = capture(3) + 30 * kMs;
        AWAIT("block 3 concealed", blocks() == 4);
        got = events();
        QCOMPARE(got[4].capture, capture(3));
        QCOMPARE(got[5].kind, QString("lost"));
    }

    // --- While the writer settles onto D (Android 0.9.5-rc4) ---

    QStringList kinds()
    {
        QStringList out;
        for (const Event& e : events()) {
            out << e.kind;
        }
        return out;
    }

    // What the next hello says was lost, a second on: sent before that turn conceals anything.
    double lostInNextHello()
    {
        while (m_Host->hello(0)) {
        }
        *m_Now += 1000 * kMs;
        std::optional<FakeAudioHost::Got> h = m_Host->hello();
        return h ? h->json.value("lost").toDouble(-1) : -1;
    }

    void whileSettlingABlockOnItsWayIsPlayedNotConcealed()
    {
        // Easing onto D, the delay published is about the sound's own arrival: 70 ms here, which
        // at D conceals block 1 at its capture (70 - aheadMs 60 - concealGuardMs 10), before it
        // could have come. Settling, not before it is as late as the blocks come (5 ms) and
        // joinConcealMarginMs (30) more.
        m_Sink.settles = true;
        *m_Delay = 70 * kMs;
        start();
        HELLO(h);
        *m_Now = capture(0) + 5 * kMs;
        m_Host->sendBlock(0, capture(0), 0);
        RECEIVED(2);
        *m_Now = capture(2) + 5 * kMs;
        m_Host->sendBlock(2, capture(2), 200);
        RECEIVED(4);
        *m_Now = capture(1) + 20 * kMs;
        SETTLE();
        QCOMPARE(blocks(), 1);
        *m_Now = capture(1) + 25 * kMs;
        m_Host->sendBlock(1, capture(1), 100);
        AWAIT("three blocks", blocks() == 3);
        QCOMPARE(kinds(), (QStringList{"block", "block", "block"}));
        QCOMPARE(firstSamples(), (QList<int>{0, 100, 200}));
        QCOMPARE(m_Audio->joinDiscards(), 0);
        QCOMPARE(lostInNextHello(), 0.0);
    }

    void whileSettlingABlockThatNeverComesIsAJoinDiscardNotALoss()
    {
        m_Sink.settles = true;
        *m_Delay = 70 * kMs;
        start();
        HELLO(h);
        *m_Now = capture(0) + 5 * kMs;
        m_Host->sendBlock(0, capture(0), 0);
        RECEIVED(2);
        *m_Now = capture(2) + 5 * kMs; // capture(1) + 15
        m_Host->sendBlock(2, capture(2), 200);
        RECEIVED(4);
        // Asked for while a resend could still come before its floor (at D it had expired already).
        *m_Now = capture(1) + 21 * kMs;
        SETTLE();
        {
            NACK(n);
            QCOMPARE(n.pairs[0], (QPair<quint32, quint16>(1, 0x7fff)));
        }
        *m_Now = capture(1) + 34 * kMs;
        SETTLE();
        QCOMPARE(blocks(), 1);
        // At capture + 5 + 30: concealed, and counted as discarded while joining.
        *m_Now = capture(1) + 35 * kMs;
        AWAIT("the concealed block", blocks() == 3);
        const std::vector<Event> got = events();
        QCOMPARE(kinds(), (QStringList{"block", "block", "joinDiscard", "block"}));
        QCOMPARE(got[1].capture, capture(1));
        QCOMPARE(got[1].arrival, StrmQtAudio::kNoTime);
        QCOMPARE(got[2].capture, capture(1));
        QCOMPARE(got[2].frames, 480);
        QCOMPARE(got[3].capture, capture(2));
        QCOMPARE(m_Audio->joinDiscards(), 1);
        QCOMPARE(lostInNextHello(), 0.0);
    }

    void aGapIsHeldPastSixHundredMs()
    {
        // A D of 1 s: block 1's deadline is capture + 1000 - 60 - 10. With 80 blocks (800 ms)
        // after it in, it is still held for a resend, not concealed: the window is 1.28 s, not
        // 640 ms (Android 0.9.5-rc6).
        *m_Delay = 1000 * kMs;
        start();
        HELLO(h);
        *m_Now = capture(80) + 5 * kMs;
        m_Host->sendBlock(0, capture(0), 0);
        for (int s = 2; s <= 80; s++) {
            m_Host->sendBlock(s, capture(s), s * 10);
        }
        RECEIVED(1 + 80); // the hello, then blocks 0 and 2..80
        QCOMPARE(blocks(), 1);
        QCOMPARE(kinds(), (QStringList{"block"}));
        m_Host->sendBlock(1, capture(1), 10);
        AWAIT("all 81", blocks() == 81);
        const QList<int> first = firstSamples();
        for (int s = 0; s <= 80; s++) {
            QCOMPARE(first.value(s), s * 10);
        }
        QVERIFY(!kinds().contains("lost"));
    }

    void aControlCarriesTheHostsMode()
    {
        start();
        HELLO(h);
        m_Host->send(m_Host->control(0, "{\"mode\":{\"synced\":false,\"atHostNs\":7000,\"jump\":false},"
                                         "\"prevMode\":{\"synced\":true,\"atHostNs\":0,\"jump\":false}}"));
        AWAIT("the mode", m_Together->modes().has_value());
        QVERIFY(!m_Together->modes()->mode.synced);
        QCOMPARE(m_Together->modes()->mode.atHostNs, qint64(7000));
        QVERIFY(m_Together->modes()->prev && m_Together->modes()->prev->synced);
        // A malformed one is ignored; a want-only control leaves it.
        m_Host->send(m_Host->control(1, "{\"mode\":{\"synced\":\"x\"}}"));
        m_Host->send(m_Host->control(2, "{\"want\":\"pcm\"}"));
        RECEIVED(3);
        QCOMPARE(m_Together->modes()->mode.atHostNs, qint64(7000));
        // A move without a mode: the host runs no modes now.
        m_Host->send(m_Host->control(3, kMove300));
        AWAIT("the mode cleared", !m_Together->modes().has_value());
    }

    void atDAGapIsConcealedByItsDueAsBefore()
    {
        // Not settling: block 1 is concealed at capture + 80 - 60 - 10, as block 2 shows the gap,
        // and when it comes after all it is too late to play.
        *m_Delay = 80 * kMs;
        start();
        HELLO(h);
        *m_Now = capture(0) + 5 * kMs;
        m_Host->sendBlock(0, capture(0), 0);
        RECEIVED(2);
        *m_Now = capture(2) + 5 * kMs;
        m_Host->sendBlock(2, capture(2), 200);
        AWAIT("the concealed block", blocks() == 3);
        QVERIFY(!m_Host->nack(20));
        *m_Now = capture(1) + 18 * kMs;
        m_Host->sendBlock(1, capture(1), 100);
        *m_Now = capture(3) + 5 * kMs;
        m_Host->sendBlock(3, capture(3), 300);
        AWAIT("block 3", blocks() == 4);
        const std::vector<Event> got = events();
        QCOMPARE(kinds(), (QStringList{"block", "block", "lost", "block", "block"}));
        QCOMPARE(got[2].capture, capture(1));
        QCOMPARE(got[4].capture, capture(3));
        QCOMPARE(m_Audio->joinDiscards(), 0);
        QCOMPARE(lostInNextHello(), 1.0);
    }

    void aStallIsConcealedByItsDeadlineWithinOneTurn()
    {
        // The receive thread turns on each datagram, and otherwise when its socket times out: in
        // a stall, at the next block's deadline, not up to 50 ms after it.
        m_Env.soTimeoutMs = 50;
        *m_Delay = 200 * kMs; // conceal at capture + 200 - aheadMs 60 - concealGuardMs 10 = + 130 ms
        start();
        HELLO(h);
        *m_Now = capture(0) + 5 * kMs;
        m_Host->sendBlock(0, capture(0), 0);
        AWAIT("block 0", blocks() == 1);
        // Block 1's deadline is far: a turn at least every 50 ms.
        SETTLE();
        QCOMPARE(m_Audio->turnTimeoutMs(), 50);
        // 3 ms before it: the socket waits 3 ms, not 50.
        *m_Now = capture(1) + 127 * kMs;
        SETTLE();
        QCOMPARE(blocks(), 1);
        QCOMPARE(m_Audio->turnTimeoutMs(), 3);
        // At it: concealed on the next turn.
        *m_Now = capture(1) + 130 * kMs;
        const int ticks = m_Audio->ticks();
        AWAIT("a turn at the deadline", m_Audio->ticks() >= ticks + 2);
        QCOMPARE(blocks(), 2);
        QCOMPARE(events()[1].capture, capture(1));
        QCOMPARE(events()[1].arrival, StrmQtAudio::kNoTime);
        // And block 2's, 10 ms on, is next.
        SETTLE();
        QCOMPARE(m_Audio->turnTimeoutMs(), 10);
    }

    void theTurnWaitsUntilTheNextDeadline()
    {
        QCOMPARE(StrmQtAudio::turnTimeoutMs(3'200'000LL, 50), 4);
        QCOMPARE(StrmQtAudio::turnTimeoutMs(3 * kMs, 50), 3);
        QCOMPARE(StrmQtAudio::turnTimeoutMs(400 * kMs, 50), 50);
        QCOMPARE(StrmQtAudio::turnTimeoutMs(std::numeric_limits<qint64>::max(), 50), 50);
        // Due now, or past (never 0: that is no timeout at all).
        QCOMPARE(StrmQtAudio::turnTimeoutMs(0, 50), 1);
        QCOMPARE(StrmQtAudio::turnTimeoutMs(-7 * kMs, 50), 1);
        QCOMPARE(StrmQtAudio::turnTimeoutMs(1, 50), 1);
        QCOMPARE(StrmQtAudio::turnTimeoutMs(30 * kMs, 5), 5);
    }

    void aBlockBehindAConcealedGapCarriesItsOwnArrival()
    {
        *m_Delay = 100 * kMs; // conceal at capture + 30 ms
        start();
        HELLO(h);
        *m_Now = capture(0) + 5 * kMs;
        m_Host->sendBlock(0, capture(0), 0);
        RECEIVED(2);
        *m_Now = capture(2) + 6 * kMs;
        m_Host->sendBlock(2, capture(2), 200);
        RECEIVED(4);
        QCOMPARE(blocks(), 1);
        // Block 1 never comes: concealed at its deadline, and block 2 goes out behind it.
        *m_Now = capture(1) + 40 * kMs;
        AWAIT("the concealed block and the one behind it", blocks() == 3);
        const std::vector<Event> got = events();
        QCOMPARE(got[0].arrival, capture(0) + 5 * kMs);
        // A concealment did not arrive: no arrival to count.
        QCOMPARE(got[1].arrival, StrmQtAudio::kNoTime);
        // Block 2 waited for the gap, but it arrived 6 ms after its capture, not at the flush.
        QCOMPARE(got[3].capture, capture(2));
        QCOMPARE(got[3].arrival, capture(2) + 6 * kMs);
    }

    void withNoDelayAGapIsFadedOverOnceABlock40msLaterIsIn()
    {
        start();
        HELLO(h);
        for (int s : {0, 2, 3, 4}) {
            m_Host->sendBlock(s, capture(s), s * 100);
        }
        RECEIVED(8);
        ADVANCE(500);
        QCOMPARE(blocks(), 1);
        m_Host->sendBlock(5, capture(5), 500);
        AWAIT("the rest", blocks() == 6);
        const std::vector<Event> got = events();
        QCOMPARE(got[2].kind, QString("lost"));
        QCOMPARE(got[2].capture, capture(1));
        QCOMPARE(got[1].kind, QString("block"));
        QCOMPARE(got[1].capture, capture(1));
        // Block 2 is ramped in after the fade: its first sample is near 0, the rest as sent.
        const QList<int> rest{0, 300, 400, 500};
        QCOMPARE(firstSamples().mid(2, 4), rest);
        *m_Now += 1000 * kMs;
        std::optional<FakeAudioHost::Got> later;
        do {
            later = m_Host->hello();
        } while (later && later->header.seq < 1);
        QVERIFY(later);
        QCOMPARE(later->json.value("lost").toDouble(), 1.0);
    }

    void aSubscribeThatThrowsFallsBackAndIsTriedAgain()
    {
        // A bug on the subscribe thread must not leave the player never asking again: its answer
        // is not understood, and it is tried again 10 s on.
        auto calls = std::make_shared<std::atomic<int>>(0);
        auto real = m_Env.subscriber;
        m_Env.subscriber = [calls, real](const QByteArray& body, const Can& can) {
            const int n = ++*calls;
            if (n == 1) {
                throw std::runtime_error("a parser bug");
            }
            if (n == 2) {
                throw 42; // not even an exception
            }
            return real(body, can);
        };
        start();
        AWAIT("the fallback", status() == "Moonlight's sound (StrmQt's answer was not understood)");
        QVERIFY(!m_Audio->starting());
        ADVANCE(9999);
        QCOMPARE(calls->load(), 1);
        *m_Now += kMs;
        AWAIT("the second try", calls->load() == 2);
        SETTLE();
        QCOMPARE(status(), QString("Moonlight's sound (StrmQt's answer was not understood)"));
        *m_Now += 10'000 * kMs;
        AWAIT("the third try", calls->load() == 3);
        HELLO(h);
        QCOMPARE(int(h.header.seq), 0);
        m_Host->sendBlock(0, m_Now->load(), 0);
        AWAIT("a block", blocks() == 1);
        QVERIFY(m_Audio->playing());
    }

    void anOldHostFallsBack()
    {
        m_Server->setAudioHost(nullptr);
        start();
        AWAIT("the 404", status() == "Moonlight's sound (StrmQt is older)");
        QVERIFY(!m_Audio->playing());
        QCOMPARE(bodies(), 1);
        ADVANCE(9999);
        QCOMPARE(bodies(), 1);
        *m_Now += kMs;
        AWAIT("the retry", bodies() == 2);
    }

    void noPacketsFallsBackAndRetries()
    {
        start();
        {
            HELLO(h);
            QCOMPARE(int(h.header.seq), 0);
        }
        const qint64 first = m_Host->session();
        *m_Now += 1000 * kMs;
        {
            HELLO(h);
            QCOMPARE(int(h.header.seq), 1);
        }
        *m_Now += 1001 * kMs;
        AWAIT("the fallback", status() == "Moonlight's sound (no sound from StrmQt for 2 s)");
        QVERIFY(!m_Audio->playing());
        // The session is kept while the host keeps it: the hellos go on.
        *m_Now = kT0 + 3001 * kMs;
        std::optional<FakeAudioHost::Got> h;
        do {
            h = m_Host->hello();
        } while (h && h->header.seq < 3);
        QVERIFY(h);
        QCOMPARE(qint64(h->header.session), first);
        // 5 s without sound: the host has let it go, and so does the player. A new one 10 s after the last.
        *m_Now = kT0 + 5000 * kMs;
        AWAIT("the drop", status() == "Moonlight's sound (no sound from StrmQt for 5 s)");
        SETTLE();
        while (m_Host->hello(0)) {
        }
        ADVANCE(1000);
        QVERIFY(!m_Host->hello(20));
        *m_Now = kT0 + 10'000 * kMs - 1;
        SETTLE();
        QCOMPARE(bodies(), 1);
        *m_Now = kT0 + 10'000 * kMs;
        AWAIT("the retry", bodies() == 2);
        HELLO(again);
        QCOMPARE(qint64(again.header.session), first + 1);
        QCOMPARE(int(again.header.seq), 0);
        m_Host->sendBlock(7, m_Now->load(), 700);
        AWAIT("a block", blocks() == 1);
        QVERIFY(m_Audio->playing());
    }

    void aStallShorterThanTheSessionResumesWithoutResubscribing()
    {
        start();
        HELLO(h);
        const quint32 first = m_Host->session();
        m_Host->sendBlock(0, capture(0), 0);
        AWAIT("a block", blocks() == 1);
        QVERIFY(m_Audio->playing());
        *m_Now += 3000 * kMs;
        AWAIT("the fallback", status() == "Moonlight's sound (no sound from StrmQt for 2 s)");
        QVERIFY(!m_Audio->playing());
        // The network comes back: the next packet of the same session plays at once.
        m_Host->sendBlock(300, capture(300), 300);
        AWAIT("the block after the stall", blocks() == 2);
        QVERIFY(m_Audio->playing());
        QCOMPARE(status(), QString("PCM 16-bit 48 kHz from StrmQt"));
        QCOMPARE(bodies(), 1);
        QCOMPARE(m_Host->session(), first);
        // After the silence it comes in from near 0, not with a step.
        QVERIFY(events().back().pcm[0] <= (300 << 16) / 480 + 1);
    }

    void aStallLongerThanTheSessionResubscribes()
    {
        start();
        HELLO(h);
        const qint64 first = m_Host->session();
        qint64 last = kT0;
        for (int k = 0; k < 8; k++) {
            last = kT0 + k * 1500 * kMs;
            *m_Now = last;
            m_Host->sendBlock(k, last, 0);
            RECEIVED(2 * (k + 1));
        }
        QVERIFY(m_Audio->playing());
        *m_Now = last + 4999 * kMs;
        SETTLE();
        QCOMPARE(bodies(), 1);
        // More than 10 s since the subscribe: a new one at once.
        *m_Now = last + 5000 * kMs;
        AWAIT("the new subscribe", bodies() == 2);
        HELLO_NOT_OF(next, first);
        QCOMPARE(qint64(next.header.session), first + 1);
        QCOMPARE(int(next.header.seq), 0);
    }

    void aReceiveErrorReopensTheSocketAndGoesOn()
    {
        auto failures = std::make_shared<std::atomic<int>>(0);
        auto opened = std::make_shared<std::atomic<int>>(0);
        m_Env.sockets = [failures, opened]() -> std::unique_ptr<UdpSocket> {
            ++*opened;
            return std::make_unique<Flaky>(UdpSocket::open(), failures);
        };
        m_Env.reopenWaitMs = 1;
        start();
        HELLO(firstHello);
        const quint32 session = firstHello.header.session;
        m_Host->sendBlock(0, capture(0), 0);
        AWAIT("a block", blocks() == 1);
        // Not the end of the host's sound for the stream: a new socket, greeted at once so the
        // host sends to it.
        *failures = 1;
        AWAIT("a new socket", opened->load() == 2);
        std::optional<FakeAudioHost::Got> h;
        do {
            h = m_Host->hello();
        } while (h && h->header.seq < 1);
        QVERIFY(h);
        QCOMPARE(h->header.session, session);
        m_Host->sendBlock(1, capture(1), 100);
        AWAIT("the next block", blocks() == 2);
        QVERIFY(m_Audio->playing());
        QCOMPARE(bodies(), 1);
    }

    void fiveReceiveErrorsInARowGiveUp()
    {
        auto failures = std::make_shared<std::atomic<int>>(0);
        auto opened = std::make_shared<std::atomic<int>>(0);
        m_Env.sockets = [failures, opened]() -> std::unique_ptr<UdpSocket> {
            ++*opened;
            return std::make_unique<Flaky>(UdpSocket::open(), failures);
        };
        m_Env.reopenWaitMs = 1;
        start();
        HELLO(h);
        *failures = std::numeric_limits<int>::max();
        AWAIT("the end", status() == "Moonlight's sound (StrmQt's sound stopped: Network is unreachable)");
        QCOMPARE(opened->load(), 5);
        QVERIFY(!m_Audio->playing());
        QVERIFY(!m_Audio->starting());
        const int ticks = m_Audio->ticks();
        QThread::msleep(30);
        QCOMPARE(m_Audio->ticks(), ticks);
    }

    void aDecoderThatThrowsIsConcealedOver()
    {
        m_Env.decoders = [](int format, int rate, int channels) -> std::unique_ptr<AudioDecoder> {
            return std::make_unique<Breaks>(AudioDecoder::create(format, rate, channels));
        };
        start();
        HELLO(h);
        for (int s = 0; s < 3; s++) {
            m_Host->sendBlock(s, capture(s), s * 100);
        }
        AWAIT("three blocks", blocks() == 3);
        const std::vector<Event> got = events();
        QCOMPARE(got[2].kind, QString("lost"));
        QCOMPARE(got[2].capture, capture(1));
        QCOMPARE(got[3].capture, capture(2));
        QVERIFY(m_Audio->playing());
        QCOMPARE(status(), QString("PCM 16-bit 48 kHz from StrmQt, 1 block undecodable"));
    }

    void aSinkThatThrowsFallsBack()
    {
        start();
        HELLO(h);
        m_Sink.throws = true;
        m_Host->sendBlock(0, capture(0), 0);
        AWAIT("the fallback", status() == "Moonlight's sound (fault in StrmQt's sound: std::logic_error)");
        QVERIFY(!m_Audio->playing());
        // The thread lives on, and tries again 10 s later.
        ADVANCE(1);
        *m_Now += 10'000 * kMs;
        AWAIT("the retry", bodies() == 2);
        HELLO(again);
        QCOMPARE(int(again.header.seq), 0);
        m_Host->sendBlock(5, m_Now->load(), 500);
        AWAIT("a block", blocks() == 1);
        QVERIFY(m_Audio->playing());
    }

    void opusIsNotRampedIn()
    {
        // Opus's own concealment carries the sound on; a PCM decoder stands in for libopus here.
        m_Env.decoders = [](int, int rate, int channels) {
            return AudioDecoder::create(AudioDecoder::kPcm16, rate, channels);
        };
        m_Host->setFormat("opus", 48000, 2, 480);
        start();
        HELLO(h);
        for (int s : {0, 2, 3, 4, 5}) {
            m_Host->send(m_Host->seal(m_Host->session(), s, capture(s), m_Host->pcm16(s * 100), Format::Opus,
                                      m_Host->key(), 480));
        }
        AWAIT("the rest", blocks() == 6);
        QCOMPARE(events()[2].kind, QString("lost"));
        QCOMPARE(events()[3].pcm[0], 200 << 16);
    }

    void opusIsRampedInAfterBlocksThatWereOnlyCounted()
    {
        // A gap of a whole window is only counted: no Opus concealment ran over it, so the next
        // block would start at full level right after silence. It is ramped in, as PCM and FLAC are.
        m_Env.decoders = [](int, int rate, int channels) {
            return AudioDecoder::create(AudioDecoder::kPcm16, rate, channels);
        };
        m_Host->setFormat("opus", 48000, 2, 480);
        start();
        HELLO(h);
        auto opus = [&](qint64 seq, int base) {
            m_Host->send(m_Host->seal(m_Host->session(), seq, capture(seq), m_Host->pcm16(base), Format::Opus,
                                      m_Host->key(), 480));
        };
        // A whole window is 128 blocks (Android 0.9.5-rc6).
        opus(0, 0);
        AWAIT("block 0", blocks() == 1);
        opus(200, 1000);
        AWAIT("block 200", blocks() == 2);
        QCOMPARE(events()[1].kind, QString("lost"));
        std::optional<Event> block = lastBlock();
        QVERIFY(block);
        QCOMPARE(block->capture, capture(200));
        QVERIFY(block->pcm[0] >= 0 && block->pcm[0] <= (1000 << 16) / 480 + 1);
        QCOMPARE(block->pcm[479 * 2], 1479 << 16);
        // A block after it plays as it came.
        opus(201, 2000);
        AWAIT("block 201", blocks() == 3);
        QCOMPARE(lastBlock()->pcm[0], 2000 << 16);
    }

    void aControlThatWantsAnotherFormatResubscribes()
    {
        start();
        HELLO(h);
        m_Host->sendBlock(0, capture(0), 0);
        AWAIT("a block", blocks() == 1);
        const quint32 first = m_Host->session();
        // The session is PCM; the host now wants this player on Opus: asked again at once, with the same can.
        m_Host->send(m_Host->control(0, want("opus")));
        AWAIT("the new subscribe", bodies() == 2);
        AWAIT("the new session", m_Audio->sessions() == 2);
        QCOMPARE(m_Server->audioBodies().value(0), m_Server->audioBodies().value(1));
        QCOMPARE(m_Host->session(), first + 1);
        QVERIFY(!m_Audio->starting());
    }

    void aFormatPostedFromSettingsResubscribes()
    {
        start();
        HELLO(h);
        HostSettings settings("127.0.0.1", m_Server->port(), m_Fingerprint, m_Token, [] { return QString("hdmi"); },
                              [] { return std::shared_ptr<PlayTogether>(); });
        // Settings changes the format: the stream asks again at once, with the same can.
        QVERIFY(settings.setFormat("opus"));
        AWAIT("the new subscribe", bodies() == 2);
        AWAIT("the new session", m_Audio->sessions() == 2);
        QCOMPARE(m_Server->audioBodies().value(0), m_Server->audioBodies().value(1));
        // With the stream stopped, a change asks nothing.
        m_Audio->stop();
        QVERIFY(settings.setFormat("pcm"));
        QCOMPARE(bodies(), 2);
    }

    void stopWaitsForACallThroughCurrent()
    {
        start();
        std::atomic<bool> entered{false};
        std::atomic<bool> returned{false};
        std::thread caller([&]() {
            StrmQtAudio::withCurrent([&](StrmQtAudio& running) {
                entered = true;
                std::this_thread::sleep_for(std::chrono::milliseconds(300));
                returned = true;
                (void)running.status();
            });
        });
        while (!entered) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        // Settings is calling into the stream: its stop() (and so its
        // freeing) waits until the call is done.
        m_Audio->stop();
        QVERIFY(returned.load());
        caller.join();
        QVERIFY(!StrmQtAudio::withCurrent([](StrmQtAudio&) {}));
    }

    void aWantThatMatchesIsIgnored()
    {
        start();
        HELLO(h);
        // The session is pcm16: pcm is its family, and an unknown or empty want says nothing.
        m_Host->send(m_Host->control(0, want("pcm")));
        m_Host->send(m_Host->control(1, want("")));
        m_Host->send(m_Host->control(2, want("dsd")));
        m_Host->send(m_Host->control(3, "{\"want\":7}"));
        RECEIVED(4);
        ADVANCE(1);
        QCOMPARE(bodies(), 1);
        QCOMPARE(m_Audio->sessions(), 1);
    }

    void wantResubscribesAreRateLimited()
    {
        start();
        HELLO(h);
        m_Host->send(m_Host->control(0, want("opus")));
        AWAIT("the new session", m_Audio->sessions() == 2);
        HELLO_OF_LATEST();
        // The host still disagrees, within 2 s: not asked again.
        m_Host->send(m_Host->control(0, want("opus")));
        RECEIVED(1);
        ADVANCE(1500);
        m_Host->send(m_Host->control(1, want("opus")));
        RECEIVED(2);
        QCOMPARE(bodies(), 2);
        // Once 2 s have gone, it is.
        ADVANCE(600);
        m_Host->send(m_Host->control(2, want("opus")));
        AWAIT("the third subscribe", bodies() == 3);
    }

    void controlPacketsMoveTheGroup()
    {
        start();
        HELLO(h);
        m_Host->send(m_Host->control(0, kMove300));
        AWAIT("the move", m_Together->move().toMs() == 300);
        QCOMPARE(m_Together->move().atHostNs(), 5'000'000'000LL);
        QVERIFY(m_Together->prevMove());
        QCOMPARE(m_Together->prevMove()->toMs(), 0);
        m_Host->send(m_Host->control(1, kMove500));
        AWAIT("the next move", m_Together->move().toMs() == 500);
        QCOMPARE(m_Together->prevMove()->toMs(), 300);
    }

    void aReplayedControlIsIgnored()
    {
        start();
        HELLO(h);
        const QByteArray five = m_Host->control(5, kMove300);
        m_Host->send(five);
        AWAIT("the move", m_Together->move().toMs() == 300);
        // A newer move under an older or the same number is not the host's latest: dropped.
        m_Host->send(m_Host->control(3, kMove500));
        m_Host->send(m_Host->control(5, kMove500));
        m_Host->send(five);
        m_Host->sendBlock(0, capture(0), 0); // in after them: once it counts, they were seen
        RECEIVED(3);
        QCOMPARE(m_Together->move().toMs(), 300);
        m_Host->send(m_Host->control(6, kMove500));
        AWAIT("the next move", m_Together->move().toMs() == 500);
    }

    void aForeignPacketIsIgnored()
    {
        start();
        HELLO(h);
        QByteArray otherKey(16, 0);
        otherKey[0] = 1;
        const QByteArray pcm = m_Host->pcm16(0);
        const quint32 session = m_Host->session();
        QList<QByteArray> foreign;
        foreign += m_Host->seal(session, 0, capture(0), pcm, Format::Pcm16, SessionKey{otherKey, 3}, 480);
        foreign += m_Host->seal(session + 1, 1, capture(1), pcm, Format::Pcm16, m_Host->key(), 480);
        foreign += m_Host->seal(session, 2, capture(2), pcm, Format::Pcm24, m_Host->key(), 480);
        foreign += m_Host->seal(session, 3, capture(3), pcm, Format(9), m_Host->key(), 480);
        foreign += QByteArray("STQA\x01\x01\x00\x00", 8);
        foreign += QByteArray(kMaxDatagram, 0);
        m_Host->send(foreign);
        ADVANCE(1);
        ADVANCE(1);
        QCOMPARE(m_Audio->received(), 0);
        QCOMPARE(blocks(), 0);
        QVERIFY(!m_Audio->playing());
        // None of it counted as the host's: still nothing heard 2 s after subscribing.
        *m_Now = kT0 + 2001 * kMs;
        AWAIT("the fallback", status() == "Moonlight's sound (no sound from StrmQt for 2 s)");
    }

    void aChangedHostClockFallsBack()
    {
        start();
        HELLO(h);
        // Before the player knows the host's clock, the session is taken as it is.
        m_Host->sendBlock(0, capture(0), 0);
        AWAIT("a block", blocks() == 1);
        QVERIFY(m_Audio->playing());
        *m_HostClockId = 0xab;
        ADVANCE(1);
        QVERIFY(m_Audio->playing());
        *m_HostClockId = 0xcd;
        AWAIT("the fallback", status() == "Moonlight's sound (host clock changed)");
        QVERIFY(!m_Audio->playing());
        m_Host->setClockId("00000000000000cd");
        *m_Now += 10'000 * kMs;
        AWAIT("the new session", bodies() == 2);
        HELLO(again);
        QCOMPARE(int(again.header.seq), 0);
        m_Host->sendBlock(9, m_Now->load(), 0);
        AWAIT("a block", blocks() == 2);
        QCOMPARE(status(), QString("PCM 16-bit 48 kHz from StrmQt"));
    }

    void aSessionOnAnotherClockIsNeverGreetedAndIsAskedForLessOften()
    {
        // The player still follows the host's old clock (or the host has a new one it has not seen).
        *m_HostClockId = 0xab;
        m_Host->setClockId("00000000000000cd");
        start();
        AWAIT("the first mismatch", m_Audio->clockMismatches() == 1);
        QCOMPARE(status(), QString("Moonlight's sound (host clock changed)"));
        SETTLE();
        // No hello: a hello is what keeps a session alive on the host, and this one is no use.
        QVERIFY(!m_Host->hello(50));
        // Asked again 2 s on, once...
        ADVANCE(1999);
        QCOMPARE(bodies(), 1);
        *m_Now += kMs;
        AWAIT("the second mismatch", m_Audio->clockMismatches() == 2);
        SETTLE();
        QVERIFY(!m_Host->hello(50));
        // ...then every 10 s.
        ADVANCE(9999);
        QCOMPARE(bodies(), 2);
        *m_Now += kMs;
        AWAIT("the third mismatch", m_Audio->clockMismatches() == 3);
        SETTLE();
        QVERIFY(!m_Host->hello(50));
        // On the same clock again: the session is taken, greeted and played.
        m_Host->setClockId("00000000000000ab");
        *m_Now += 10'000 * kMs;
        AWAIT("the new session", bodies() == 4);
        HELLO(h);
        QCOMPARE(int(h.header.seq), 0);
        QCOMPARE(m_Audio->clockMismatches(), 0);
        m_Host->sendBlock(0, m_Now->load(), 0);
        AWAIT("a block", blocks() == 1);
        QVERIFY(m_Audio->playing());
    }

    void flacFromTheHostIsHeardAsTheReferencePcm()
    {
        m_Host->setFormat("flac16", 48000, 2, 480);
        // A player that lists FLAC: one that does not refuses a FLAC answer.
        startWith(makeCan({"pcm16", "opus", "flac16"}, {48000, 44100}, 3), [n = m_Now] { return n->load(); });
        HELLO(h);
        const std::vector<Block> vectors = ::blocks("flac-16-48000-2.json");
        for (size_t s = 0; s < vectors.size(); s++) {
            m_Host->send(m_Host->seal(m_Host->session(), qint64(s), capture(qint64(s)), vectors[s].frame,
                                      Format::Flac16, m_Host->key(), vectors[s].frames()));
        }
        AWAIT("every block", blocks() == int(vectors.size()));
        const std::vector<Event> got = events();
        for (size_t s = 0; s < vectors.size(); s++) {
            const Event& e = got[s];
            const Block& b = vectors[s];
            QCOMPARE(e.kind, QString("block"));
            QCOMPARE(e.capture, capture(qint64(s)));
            QCOMPARE(e.frames, b.frames());
            QCOMPARE(e.rate, 48000);
            QCOMPARE(e.channels, 2);
            QCOMPARE(e.bits, 16);
            // Normalised: full scale is ±2^31.
            std::vector<int32_t> expected(b.pcm.size());
            for (size_t i = 0; i < expected.size(); i++) {
                expected[i] = int32_t(uint32_t(b.pcm[i]) << 16);
            }
            QVERIFY2(e.pcm == expected, qPrintable(b.where));
        }
        QCOMPARE(status(), QString("FLAC 16-bit 48 kHz from StrmQt"));
    }

    void whatThisTvCannotPlayFallsBack()
    {
        // As on a player whose library would not load.
        m_Env.decoders = [](int format, int rate, int channels) -> std::unique_ptr<AudioDecoder> {
            return format == AudioDecoder::kOpus ? nullptr : AudioDecoder::create(format, rate, channels);
        };
        m_Host->setFormat("opus", 48000, 2, 480);
        start();
        AWAIT("Opus", status() == "Moonlight's sound (Opus not available on this PC)");
        QVERIFY(!m_Audio->playing());
        m_Server->setAudioAnswer("{\"format\":\"none\",\"why\":\"this TV cannot play 96 kHz\"}");
        *m_Now += 10'000 * kMs;
        AWAIT("the refusal", status() == "Moonlight's sound (this TV cannot play 96 kHz)");
        m_Server->setAudioAnswer("{\"session\":\"x\",\"key\":\"short\"}");
        *m_Now += 10'000 * kMs;
        AWAIT("nonsense", status() == "Moonlight's sound (StrmQt's answer was not understood)");
        QCOMPARE(bodies(), 3);
    }

    void aSessionThisTvDidNotAskForIsRefused()
    {
        // Asked for 44.1 or 48 kHz: a 96 kHz session, or blocks that are not 10 ms, would overrun
        // the sink's buffers; refused as a failed subscribe, and asked for again 10 s on.
        m_Host->setFormat("pcm16", 96000, 2, 960);
        start();
        AWAIT("the refusal", status() == "Moonlight's sound (StrmQt answered with sound this PC did not ask for)");
        QCOMPARE(m_Audio->sessions(), 0);
        QVERIFY(!m_Audio->starting());
        // Never greeted: the host lets it go.
        QVERIFY(!m_Host->hello(50));
        m_Host->setFormat("pcm16", 48000, 2, 480);
        ADVANCE(9999);
        QCOMPARE(bodies(), 1);
        *m_Now += kMs;
        AWAIT("a session", m_Audio->sessions() == 1);
        HELLO(h);
        QCOMPARE(int(h.header.seq), 0);
    }

    void aSessionIsCheckedAgainstWhatWasAsked()
    {
        const Can can = makeCan({"pcm16", "opus"}, {48000, 44100}, 2);
        auto session = [](int rate, int blockFrames) {
            Answer a;
            a.format = Format::Pcm16;
            a.formatName = "pcm16";
            a.channels = 2;
            a.rate = rate;
            a.blockFrames = blockFrames;
            return a;
        };
        QVERIFY(asked(session(48000, 480), can));
        QVERIFY(asked(session(44100, 441), can));
        QVERIFY(!asked(session(96000, 960), can));
        QVERIFY(!asked(session(48000, 960), can));
        QVERIFY(!asked(session(48000, 5760), can));
        QVERIFY(!asked(session(768000, 7680), can));
        QVERIFY(!asked(session(48000, 480), std::nullopt));
    }

    void statusNamesTheFormat()
    {
        QCOMPARE(StrmQtAudio::describe("flac24", 96000), QString("FLAC 24-bit 96 kHz from StrmQt"));
        QCOMPARE(StrmQtAudio::describe("flac16", 44100), QString("FLAC 16-bit 44.1 kHz from StrmQt"));
        QCOMPARE(StrmQtAudio::describe("pcm24", 88200), QString("PCM 24-bit 88.2 kHz from StrmQt"));
        QCOMPARE(StrmQtAudio::describe("opus", 48000), QString("Opus 48 kHz from StrmQt"));
    }

    // The host's calibration chirps

    void aChirpFromTheHostIsInTheDeliveredBlock()
    {
        // 2.1, so the LFE (channel 2) is seen to be left alone.
        m_Host->setFormat("pcm16", 48000, 3, 480);
        start();
        HELLO(h);
        const qint64 at = capture(1) + 3'700'000LL;
        CONTROL_TAKEN(0, FakeAudioHost::chirps(7, {at}));
        QCOMPARE(m_Audio->chirpsPending(), 1);
        // 200 ms of chirp from 3.7 ms into block 1: blocks 1 to 21 hold it, from frame 178 (ceil 177.6) on.
        for (int s = 0; s < 23; s++) {
            m_Host->sendBlock(s, capture(s), s * 10);
        }
        AWAIT("23 blocks", blocks() == 23);
        QCOMPARE(chirpAt(capture(1), at, 177), 0LL);
        QVERIFY(std::llabs(chirpAt(capture(1), at, 178)) > 1);
        for (int s = 0; s < 23; s++) {
            CHIRPED(QString("block %1").arg(s), pcmAt(capture(s)), sent(s * 10, 3), 3, capture(s), at, 2, {
                if (s == 0 || s == 22) {
                    QCOMPARE(added, 0);
                } else {
                    QVERIFY2(added > 0, qPrintable(QString("block %1").arg(s)));
                }
            });
        }
        // Heard to its end: no longer held.
        QCOMPARE(m_Audio->chirpsPending(), 0);
    }

    void aConcealedBlockStillChirps()
    {
        // aheadMs 60, concealGuardMs 10: block 1, never in, is concealed at capture + 30 ms.
        *m_Delay = 100 * kMs;
        start();
        HELLO(h);
        const qint64 at = capture(1) + 2 * kMs;
        CONTROL_TAKEN(0, FakeAudioHost::chirps(7, {at}));
        m_Host->sendBlock(0, capture(0), 0);
        m_Host->sendBlock(2, capture(2), 200);
        RECEIVED(5);
        QCOMPARE(blocks(), 1);
        *m_Now = capture(1) + 30 * kMs;
        AWAIT("the concealed block and the one behind it", blocks() == 3);
        const std::vector<Event> got = events();
        QCOMPARE(got[1].capture, capture(1));
        QCOMPARE(got[1].arrival, StrmQtAudio::kNoTime);
        // The concealment fades block 0's last frame down to silence, and the chirp is added over it.
        std::vector<int32_t> fade(480 * 2);
        for (int f = 0; f < 480; f++) {
            fade[size_t(f * 2)] = int32_t(qint64(479 << 16) * (479 - f) / 480);
            fade[size_t(f * 2 + 1)] = fade[size_t(f * 2)];
        }
        CHIRPED("the concealment", got[1].pcm, fade, 2, capture(1), at, -1, QVERIFY(added > 0));
        // The block after it is ramped in, then chirped: the chirp itself is never ramped.
        std::vector<int32_t> ramped = sent(200, 2);
        StrmQtAudio::rampIn(ramped.data(), 480, 2);
        QCOMPARE(got[3].capture, capture(2));
        CHIRPED("the block after", got[3].pcm, ramped, 2, capture(2), at, -1, QVERIFY(added > 0));
    }

    void aCancelledRunChirpsNoMore()
    {
        start();
        HELLO(h);
        const qint64 at = capture(1);
        CONTROL_TAKEN(0, FakeAudioHost::chirps(7, {at}));
        m_Host->sendBlock(0, capture(0), 0);
        m_Host->sendBlock(1, capture(1), 100);
        AWAIT("two blocks", blocks() == 2);
        CHIRPED("block 1", pcmAt(capture(1)), sent(100, 2), 2, capture(1), at, -1, QVERIFY(added > 0));
        QCOMPARE(m_Audio->chirpsPending(), 1);
        // Cancelled 10 ms into it: the rest is not heard.
        CONTROL_TAKEN(1, FakeAudioHost::cancelChirps(7));
        QCOMPARE(m_Audio->chirpsPending(), 0);
        for (int s = 2; s < 5; s++) {
            m_Host->sendBlock(s, capture(s), s * 100);
        }
        AWAIT("five blocks", blocks() == 5);
        for (int s = 2; s < 5; s++) {
            QVERIFY(chirpFrames(capture(s), at) > 0);
            QVERIFY2(pcmAt(capture(s)) == sent(s * 100, 2), qPrintable(QString("block %1").arg(s)));
        }
    }

    void theCanSaysItChirps()
    {
        // This player synthesises version-1 chirps: "chirp":1, right after the channels.
        const Can plain = makeCan({"pcm16"}, {48000}, 2);
        QCOMPARE(request(plain),
                 QByteArray("{\"can\":{\"formats\":[\"pcm16\"],\"rates\":[48000],\"channels\":2,\"chirp\":1},"
                            "\"format\":\"auto\"}"));
        start();
        HELLO(h);
        QCOMPARE(m_Server->audioBodies().value(0),
                 QString("{\"can\":{\"formats\":[\"opus\",\"pcm16\"],\"rates\":[44100,48000],\"channels\":3,"
                         "\"chirp\":1},\"format\":\"auto\"}"));
    }

    void aControlWithoutChirpsChangesNothing()
    {
        // A run with no control, then one with the host's other controls: the same sound, bit for bit.
        std::vector<std::vector<int32_t>> plain;
        for (int run = 0; run < 2; run++) {
            start();
            HELLO_OF_LATEST();
            if (run == 1) {
                CONTROL_TAKEN(0, kMove300);
                CONTROL_TAKEN(1, want("pcm"));
            }
            for (int s = 0; s < 3; s++) {
                m_Host->sendBlock(s, capture(s), s * 100);
            }
            AWAIT("three blocks", blocks() == 3);
            for (int s = 0; s < 3; s++) {
                if (run == 0) {
                    plain.push_back(pcmAt(capture(s)));
                } else {
                    QVERIFY2(pcmAt(capture(s)) == plain[size_t(s)], qPrintable(QString("block %1").arg(s)));
                }
            }
            QCOMPARE(m_Audio->chirpsPending(), 0);
            m_Audio->stop();
            std::lock_guard<std::mutex> l(m_Sink.lock);
            m_Sink.events.clear();
        }
    }

    void chirpsAreHeldByTheHostsClock()
    {
        // The window a chirp is held in is the host's time, not this player's: the host's clock
        // reads 1000 s here, the player's own 100 s.
        auto hostNow = std::make_shared<std::atomic<qint64>>(StrmQtAudio::kNoTime);
        startWith(makeCan({"pcm16"}, {48000}, 2), [hostNow] { return hostNow->load(); });
        HELLO(hello);
        const qint64 h = 1'000'000 * kMs;
        // Before the host's clock is known, held whatever the time: mix prunes it by capture time.
        CONTROL_TAKEN(0, FakeAudioHost::chirps(7, {h + 5 * kMs}));
        QCOMPARE(m_Audio->chirpsPending(), 1);
        // Near the host's now: held. Near the player's own, 900 s before the host's: not.
        *hostNow = h;
        CONTROL_TAKEN(1, FakeAudioHost::chirps(7, {h + 5 * kMs, h + 500 * kMs, h + 900 * kMs, m_Now->load()}));
        QCOMPARE(m_Audio->chirpsPending(), 3);
        m_Host->sendBlock(0, h, 0);
        AWAIT("a block", blocks() == 1);
        CHIRPED("the block", pcmAt(h), sent(0, 2), 2, h, h + 5 * kMs, -1, QVERIFY(added > 0));
    }

    void aNewSessionForgetsTheLastOnesChirps()
    {
        // A host restart starts its clock, and its run ids, afresh: what the session before held is
        // not this one's to play.
        *m_HostClockId = 0xab;
        start();
        HELLO(h);
        CONTROL_TAKEN(0, FakeAudioHost::chirps(7, {capture(1)}));
        QCOMPARE(m_Audio->chirpsPending(), 1);
        *m_HostClockId = 0xcd;
        AWAIT("the fallback", status() == "Moonlight's sound (host clock changed)");
        m_Host->setClockId("00000000000000cd");
        *m_Now += 2000 * kMs;
        AWAIT("the new session", m_Audio->sessions() == 2);
        QCOMPARE(m_Audio->chirpsPending(), 0);
        HELLO_OF_LATEST();
        m_Host->sendBlock(0, capture(1), 100);
        AWAIT("a block", blocks() == 1);
        QVERIFY(pcmAt(capture(1)) == sent(100, 2));
    }
};

int runStrmQtAudioTests(int argc, char** argv)
{
    StrmQtAudioTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_strmqtaudio.moc"
