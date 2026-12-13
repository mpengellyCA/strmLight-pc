// StrmQt fork: the host's own sound end to end on this computer, headless:
// the fake StrmQt host's audio stream on UDP (FakeAudioHost), the receiver
// (StrmQtAudio), HostSound, the audio writer and the PipeWire sink on the
// private PipeWire. What is heard is what the sink was given, timed by the
// sink's own timestamps (pw_stream_get_time_n): the clock the writer aims by.
#include "fakeaudiohost.h"
#include "fakestrmqt.h"
#include "privatepipewire.h"
#include "testcert.h"

#include "audioscheduler.h"
#include "certpin.h"
#include "chirp.h"
#include "hostsound.h"
#include "monotonic.h"
#include "pipewiresink.h"
#include "playtogether.h"
#include "strmqtaudio.h"
#include "syncsession.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QTest>

#include <atomic>
#include <cmath>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

using namespace StrmQt;

namespace {

constexpr qint64 MS = 1'000'000LL;
constexpr int RATE = 48000;
constexpr int CH = 2;
constexpr int PACKET = 240;      // Moonlight's: 5 ms
constexpr int BLOCK = 480;       // the host's: 10 ms
constexpr int D_MS = 300;
constexpr int CYCLE = 60;        // blocks before the values repeat (600 ms)
constexpr float MOONLIGHT = -0.25f;

QByteArray answerAt(int delayMs)
{
    return QString("{\"delayMs\":%1,\"tvs\":2,\"synced\":true,\"playing\":true,"
                   "\"move\":{\"fromMs\":%1,\"toMs\":%1,\"atHostNs\":\"0\",\"ratePct\":3.0}}")
            .arg(delayMs).toUtf8();
}

// The PipeWire sink, keeping what it was given (the left channel) and the
// timestamps it gave, so each frame's heard time is known afterwards.
class Recorder : public PresentedAudioSink
{
public:
    Recorder() : m_Sink(RATE, CH, PACKET) {}
    bool open() { return m_Sink.open(); }

    int rate() const override { return m_Sink.rate(); }
    int channels() const override { return m_Sink.channels(); }
    int write(const float* pcm, int frames) override
    {
        const int n = m_Sink.write(pcm, frames);
        std::lock_guard<std::mutex> lock(m_Lock);
        for (int i = 0; i < n; i++) {
            m_Left.push_back(pcm[i * CH]);
        }
        qint64 f, h;
        if (m_Sink.timestamp(f, h)) {
            m_Stamps.emplace_back(f, h);
        }
        return n;
    }
    qint64 playbackHead() override { return m_Sink.playbackHead(); }
    bool timestamp(qint64& framePosition, qint64& heardNs) override
    {
        const bool ok = m_Sink.timestamp(framePosition, heardNs);
        if (ok) {
            std::lock_guard<std::mutex> lock(m_Lock);
            m_Stamps.emplace_back(framePosition, heardNs);
        }
        return ok;
    }
    int underruns() override { return m_Sink.underruns(); }
    void setMuted(bool muted) override { m_Sink.setMuted(muted); }
    QString route() override { return m_Sink.route(); }

    std::vector<float> left()
    {
        std::lock_guard<std::mutex> lock(m_Lock);
        return m_Left;
    }
    // When frame k is heard, by the timestamp read nearest it.
    qint64 heardNs(qint64 k)
    {
        std::lock_guard<std::mutex> lock(m_Lock);
        if (m_Stamps.empty()) {
            return 0;
        }
        auto it = m_Nearest.find(k / 4800);
        size_t best = 0;
        if (it != m_Nearest.end()) {
            best = it->second;
        } else {
            qint64 bestGap = std::numeric_limits<qint64>::max();
            for (size_t i = 0; i < m_Stamps.size(); i++) {
                const qint64 gap = std::abs(m_Stamps[i].first - k);
                if (gap < bestGap) {
                    bestGap = gap;
                    best = i;
                }
            }
            m_Nearest[k / 4800] = best;
        }
        const auto [f, h] = m_Stamps[best];
        return h + (k - f) * 1'000'000'000LL / RATE;
    }

private:
    PipeWireSink m_Sink;
    std::mutex m_Lock;
    std::vector<float> m_Left;
    std::vector<std::pair<qint64, qint64>> m_Stamps;
    std::map<qint64, size_t> m_Nearest;
};

// Moonlight's sound, a packet of MOONLIGHT every 5 ms in real time.
class Moonlight
{
public:
    explicit Moonlight(std::shared_ptr<AudioScheduler> writer) : m_Writer(std::move(writer))
    {
        m_Thread = std::thread([this]() {
            std::vector<float> pcm(size_t(PACKET * CH), MOONLIGHT);
            const qint64 start = nowNs();
            for (qint64 n = 0; !m_Quit; n++) {
                const qint64 wait = start + n * 5 * MS - nowNs();
                if (wait > 0) {
                    std::this_thread::sleep_for(std::chrono::nanoseconds(wait));
                }
                m_Writer->arrived(pcm.data(), PACKET, n * 5, nowNs());
            }
        });
    }
    ~Moonlight()
    {
        m_Quit = true;
        m_Thread.join();
    }

private:
    std::shared_ptr<AudioScheduler> m_Writer;
    std::atomic<bool> m_Quit{false};
    std::thread m_Thread;
};

// The host capturing in real time: block seq is captured at start + seq *
// 10 ms and sent 2 ms later; sample f of it is 1 + (seq % CYCLE) * 480 + f
// (in 16-bit PCM), so what is heard says which block and frame it was.
class Host
{
public:
    explicit Host(FakeAudioHost& audio, bool silent = false) : m_Audio(audio), m_Silent(silent) {}
    ~Host() { stop(); }

    void start()
    {
        m_Start = nowNs();
        m_Thread = std::thread([this]() { run(); });
    }
    void stop()
    {
        m_Quit = true;
        if (m_Thread.joinable()) {
            m_Thread.join();
        }
    }
    qint64 captureNs(qint64 seq) const { return m_Start + seq * 10 * MS; }
    qint64 sent() const { return m_Sent.load(); }
    // The block whose capture is nearest `capture`, that has `cycleIndex`.
    qint64 seqFor(int cycleIndex, qint64 capture) const
    {
        const qint64 near = (capture - m_Start) / (10 * MS);
        qint64 best = near;
        qint64 bestGap = std::numeric_limits<qint64>::max();
        for (qint64 s = near - CYCLE; s <= near + CYCLE; s++) {
            if (((s % CYCLE) + CYCLE) % CYCLE == cycleIndex && std::abs(s - near) < bestGap) {
                bestGap = std::abs(s - near);
                best = s;
            }
        }
        return best;
    }

    // Faults, by seq: its second fragment held back until NACKed; sent after
    // the next block; never sent.
    std::atomic<qint64> nackThis{-1};
    std::atomic<qint64> swapThis{-1};
    std::atomic<qint64> dropThis{-1};
    std::atomic<int> resent{0};

private:
    QList<QByteArray> fragments(qint64 seq) const
    {
        if (m_Silent) {
            return m_Audio.seal(m_Audio.session(), seq, captureNs(seq), QByteArray(BLOCK * CH * 2, 0),
                                audio::Format::Pcm16, m_Audio.key(), BLOCK);
        }
        return m_Audio.block(seq, captureNs(seq), 1 + int(seq % CYCLE) * BLOCK);
    }

    void run()
    {
        QList<QByteArray> held;
        QList<QByteArray> swapped;
        for (qint64 seq = 0; !m_Quit; seq++) {
            const qint64 wait = captureNs(seq) + 2 * MS - nowNs();
            if (wait > 0) {
                std::this_thread::sleep_for(std::chrono::nanoseconds(wait));
            }
            QList<QByteArray> f = fragments(seq);
            if (seq == dropThis) {
                // Never sent, and not when asked again.
            } else if (seq == swapThis) {
                swapped = f;
            } else if (seq == nackThis) {
                held = f.mid(1);
                m_Audio.send(f.mid(0, 1));
            } else {
                m_Audio.send(f);
                if (!swapped.isEmpty()) {
                    m_Audio.send(swapped);
                    swapped.clear();
                }
            }
            // A NACK for what was held back is answered with it.
            if (!held.isEmpty()) {
                while (auto n = m_Audio.nack(0)) {
                    for (const auto& pair : n->pairs) {
                        if (qint64(pair.first) == nackThis) {
                            m_Audio.send(held);
                            held.clear();
                            resent++;
                            break;
                        }
                    }
                }
            }
            m_Sent = seq + 1;
        }
    }

    FakeAudioHost& m_Audio;
    const bool m_Silent;
    qint64 m_Start = 0;
    std::atomic<bool> m_Quit{false};
    std::atomic<qint64> m_Sent{0};
    std::thread m_Thread;
};

struct Heard
{
    qint64 seq;
    double frame;     // within its block, fractional when resampled
    qint64 offNs;     // heard - (capture + D)
    qint64 heardNs;
};

}

class HostSoundIntegrationTest : public QObject
{
    Q_OBJECT

    TestIdentity m_Identity;
    std::unique_ptr<FakeStrmQt> m_Server;
    std::unique_ptr<FakeAudioHost> m_Audio;
    std::unique_ptr<PrivatePipeWire> m_PipeWire;
    std::shared_ptr<PlayTogether> m_Together;
    std::shared_ptr<SyncSession> m_Session;
    std::unique_ptr<Recorder> m_Sink;
    std::shared_ptr<AudioScheduler> m_Writer;

    // The session, its writer on the recorded sink, and the receiver subscribed.
    bool begin()
    {
        m_PipeWire = std::make_unique<PrivatePipeWire>();
        QString why;
        if (!m_PipeWire->start(&why)) {
            qWarning() << why;
            return false;
        }
        m_Sink = std::make_unique<Recorder>();
        if (!m_Sink->open() || !m_PipeWire->link("StrmLight")) {
            return false;
        }
        m_Session->start();
        m_Writer = m_Session->audioFor(RATE, CH, PACKET);
        if (!m_Writer) {
            return false;
        }
        m_Writer->setSink(m_Sink.get());
        return m_Audio->hello(5000).has_value();
    }

    // Every host frame heard (from `fromNs`), which block and frame it was,
    // and how far off capture + D.
    std::vector<Heard> heard(const Host& host, qint64 fromNs)
    {
        std::vector<Heard> out;
        const std::vector<float> left = m_Sink->left();
        auto value = [&left](size_t k) { return double(left[k]) * 32768.0 - 1.0; };
        for (size_t k = 1; k + 1 < left.size(); k++) {
            const double n = value(k);
            // Not the host's (Moonlight's is negative, silence 0).
            if (n < 1.0 || n > CYCLE * BLOCK - 2.0) {
                continue;
            }
            // A sample that follows on from neither neighbour is not one of
            // the host's frames: a blend across the cycle's wrap (resampled)
            // or of the crossfade.
            if (std::abs(n - value(k - 1) - 1.0) > 0.01 && std::abs(value(k + 1) - n - 1.0) > 0.01) {
                continue;
            }
            const qint64 at = m_Sink->heardNs(qint64(k));
            if (at < fromNs) {
                continue;
            }
            const int cycleIndex = int(n) / BLOCK;
            const double frame = n - cycleIndex * BLOCK;
            const qint64 seq = host.seqFor(cycleIndex, at - D_MS * MS);
            const qint64 due = host.captureNs(seq) + qint64(frame * 1e9 / RATE) + D_MS * MS;
            out.push_back({seq, frame, at - due, at});
        }
        return out;
    }

    // Comes to D as a player does (Android 0.9.5-rc4): an ease from where it
    // is first heard, some 7 s at 3 %, then the few ms the stretch leaves at
    // its end trimmed out. Waits for both; false if it did not.
    bool settle()
    {
        const qint64 t0 = nowNs();
        if (!QTest::qWaitFor([this] { return m_Writer->onHostSound(); }, 3000)) {
            return false;
        }
        if (!QTest::qWaitFor([this] {
                auto plan = m_Together->plan();
                return m_Writer->playingAtD() && plan && plan->scheduled && !plan->ease;
            }, 15000)) {
            return false;
        }
        // (The stretch's flush at the ease's end leaves up to a few ms, which
        // the trim takes out over some 20 s, its PI swinging a tenth of a ms
        // or so after: waited out to within 0.15 ms, steady for half a second.)
        qint64 steadySince = 0;
        const bool trimmed = QTest::qWaitFor([this, &steadySince] {
            if (std::abs(m_Writer->smoothedErrorMs()) >= 0.15) {
                steadySince = 0;
                return false;
            }
            if (steadySince == 0) {
                steadySince = nowNs();
            }
            return nowNs() - steadySince > 500 * MS;
        }, 50000);
        qInfo() << "settled in" << (nowNs() - t0) / 1'000'000 << "ms";
        return trimmed;
    }

    // A block well after now, at the start of a cycle (as block 300 was).
    static qint64 blockAhead(const Host& host) { return (host.sent() / CYCLE + 2) * CYCLE; }

    static qint64 worst(const std::vector<Heard>& h)
    {
        qint64 w = 0;
        for (const Heard& x : h) {
            w = std::max(w, std::abs(x.offNs));
        }
        return w;
    }

private slots:
    void initTestCase() { m_Identity = TestIdentity::make("StrmQt"); }

    void init()
    {
        if (!PrivatePipeWire::isolated()) {
            QSKIP("no private PipeWire");
        }
        m_Server = std::make_unique<FakeStrmQt>(m_Identity);
        m_Audio = std::make_unique<FakeAudioHost>();
        m_Server->setAudioHost([a = m_Audio.get()] { return a->subscribe(); });
        const QString token = m_Server->pairDevice();
        const QString fingerprint = CertPin::fetch("127.0.0.1", m_Server->port(), 2000);
        m_Server->setSyncAnswer(answerAt(D_MS));
        m_Together = std::make_shared<PlayTogether>("127.0.0.1", m_Server->port(), fingerprint, token,
                                                    []() { return 0; }, []() { return nowNs(); });
        // The host's clock: the same as this one, well measured.
        m_Session = std::make_shared<SyncSession>(
                m_Together,
                []() {
                    ClockEstimate::Result r;
                    r.reference = nowNs();
                    r.samples = 20;
                    return std::optional<ClockEstimate::Result>(r);
                },
                []() { return nowNs(); });
        PlayTogether* together = m_Together.get();
        auto subscriber = audio::StrmQtAudio::subscriberFor("127.0.0.1", m_Server->port(), fingerprint, token);
        m_Session->useHostSound([together, subscriber](HostSound* sound, std::function<qint64()> hostNowNs) {
            audio::StrmQtAudio::Env env = audio::StrmQtAudio::Env::defaults();
            env.together = [together]() { return together; };
            env.tunables = [together]() { return together->tunables(); };
            env.subscriber = subscriber;
            return audio::StrmQtAudio::start("127.0.0.1", audio::Can::pc(), "auto", sound, std::move(hostNowNs),
                                             [sound]() { return sound->delayNs(); }, std::move(env));
        });
        QVERIFY(m_Together->tick());
    }

    void cleanup()
    {
        if (m_Session) {
            m_Session->stop();
        }
        m_Writer.reset();
        m_Session.reset();
        m_Sink.reset();
        m_Together.reset();
        if (m_Server) {
            m_Server->setAudioHost(nullptr);
        }
        m_Audio.reset();
        m_Server.reset();
        m_PipeWire.reset();
    }

    void hostSoundPlaysAtD()
    {
        QVERIFY(begin());
        Moonlight moonlight(m_Writer);
        Host host(*m_Audio);
        host.start();
        QVERIFY(settle());
        // In step it is trimmed, never nudged (while it eased it glided).
        const int nudges = m_Writer->nudges();
        const qint64 from = nowNs();
        QTest::qWait(3000);
        host.stop();
        const std::vector<Heard> h = heard(host, from - D_MS * MS);
        QVERIFY2(h.size() > size_t(2 * RATE), qPrintable(QString::number(h.size())));
        QVERIFY2(worst(h) < 2 * MS, qPrintable(QString("host sound %1 ms off D").arg(worst(h) / 1e6)));
        QCOMPARE(m_Writer->nudges(), nudges);
    }

    void aChirpLandsSampleExact()
    {
        QVERIFY(begin());
        Moonlight moonlight(m_Writer);
        Host host(*m_Audio, true);
        host.start();
        QVERIFY(settle());
        const qint64 chirpAt = nowNs() + 200 * MS;
        m_Audio->send(m_Audio->control(0, FakeAudioHost::chirps(1, {chirpAt})));
        QTest::qWait(200 + D_MS + 500);
        host.stop();
        // The chirp as the host means it: frame j at exactly c + j / rate.
        // Where it first reaches a tenth of its peak there, and in what was
        // heard, are the same time to within a sample (the frames heard need
        // not fall on c's grid).
        const std::optional<ChirpSpec> spec =
                ChirpSpec::fromJson(QJsonDocument::fromJson(FakeAudioHost::kAudibleChirp).object());
        QVERIFY(spec);
        double idealPeak = 0;
        for (int j = 0; j < RATE / 2; j++) {
            idealPeak = std::max(idealPeak, std::abs(StrmQt::chirpAt(*spec, double(j) / RATE)));
        }
        qint64 idealCross = -1;
        for (int j = 0; j < RATE / 2; j++) {
            if (std::abs(StrmQt::chirpAt(*spec, double(j) / RATE)) >= idealPeak / 10) {
                idealCross = qint64(j) * 1'000'000'000LL / RATE;
                break;
            }
        }
        QVERIFY(idealCross >= 0);
        const std::vector<float> left = m_Sink->left();
        float peak = 0;
        size_t first = left.size();
        for (size_t k = 0; k < left.size(); k++) {
            if (m_Sink->heardNs(qint64(k)) > chirpAt + D_MS * MS - 100 * MS) {
                first = std::min(first, k);
                peak = std::max(peak, std::abs(left[k]));
            }
        }
        QVERIFY2(peak > 0, "no chirp heard");
        qint64 heardCross = -1;
        for (size_t k = first; k < left.size(); k++) {
            if (std::abs(left[k]) >= peak / 10) {
                heardCross = m_Sink->heardNs(qint64(k)) - (chirpAt + D_MS * MS);
                break;
            }
        }
        // Within what the trim leaves after the ease (settle(): 0.15 ms) and a
        // sample: no longer sample-exact straight after a join, as on Android.
        const qint64 off = heardCross - idealCross;
        QVERIFY2(std::abs(off) <= 170'000,
                 qPrintable(QString("the chirp heard %1 us off c + D").arg(off / 1e3)));
    }

    void aLostFragmentIsNackedAndPlayed()
    {
        QVERIFY(begin());
        Moonlight moonlight(m_Writer);
        Host host(*m_Audio);
        host.start();
        QVERIFY(settle());
        const qint64 b = blockAhead(host);
        host.nackThis = b;
        QTRY_VERIFY_WITH_TIMEOUT(host.sent() > b + D_MS / 10 + 50, 8000);
        host.stop();
        QCOMPARE(host.resent.load(), 1);
        std::set<int> frames;
        qint64 off = 0;
        for (const Heard& x : heard(host, host.captureNs(b - 50))) {
            if (x.seq == b) {
                frames.insert(int(x.frame));
                off = std::max(off, std::abs(x.offNs));
            }
        }
        QVERIFY2(frames.size() >= BLOCK - 2, qPrintable(QString::number(frames.size())));
        QVERIFY2(off < 2 * MS, qPrintable(QString("%1 ms off D").arg(off / 1e6)));
    }

    void reorderedPacketsPlayInOrder()
    {
        QVERIFY(begin());
        Moonlight moonlight(m_Writer);
        Host host(*m_Audio);
        host.start();
        QVERIFY(settle());
        const qint64 b = blockAhead(host);
        host.swapThis = b;
        QTRY_VERIFY_WITH_TIMEOUT(host.sent() > b + D_MS / 10 + 50, 8000);
        host.stop();
        const std::vector<Heard> h = heard(host, host.captureNs(b - 50) + D_MS * MS);
        qint64 last = -1;
        int seen299 = 0, seen300 = 0, seen301 = 0;
        for (const Heard& x : h) {
            if (x.heardNs > host.captureNs(b + 50) + D_MS * MS) {
                break;
            }
            const qint64 position = x.seq * BLOCK + qint64(x.frame);
            QVERIFY2(position >= last, qPrintable(QString("block %1 heard after %2").arg(x.seq).arg(last / BLOCK)));
            last = position;
            seen299 += x.seq == b - 1;
            seen300 += x.seq == b;
            seen301 += x.seq == b + 1;
        }
        QVERIFY(seen299 > BLOCK - 4 && seen300 > BLOCK - 4 && seen301 > BLOCK - 4);
        QVERIFY2(worst(h) < 2 * MS, qPrintable(QString("%1 ms off D").arg(worst(h) / 1e6)));
    }

    void aMissingBlockIsConcealed()
    {
        QVERIFY(begin());
        Moonlight moonlight(m_Writer);
        Host host(*m_Audio);
        host.start();
        QVERIFY(settle());
        const qint64 b = blockAhead(host);
        host.dropThis = b;
        QTRY_VERIFY_WITH_TIMEOUT(host.sent() > b + D_MS / 10 + 50, 8000);
        host.stop();
        const qint64 hole = host.captureNs(b) + D_MS * MS;
        // Its place is filled from the host's stream, not Moonlight's, and
        // what is around it stays on D.
        const std::vector<float> left = m_Sink->left();
        int moonlightThere = 0;
        for (size_t k = 0; k < left.size(); k++) {
            const qint64 at = m_Sink->heardNs(qint64(k));
            if (at >= hole - 30 * MS && at < hole + 40 * MS && left[k] < 0) {
                moonlightThere++;
            }
        }
        QCOMPARE(moonlightThere, 0);
        // The PCM concealment: block 299's last sample faded to nothing over
        // block 300's 10 ms, heard where block 300 was due.
        const double last = (1.0 + 59 * BLOCK + (BLOCK - 1)) / 32768.0;
        double previous = 1.0;
        int faded = 0;
        for (size_t k = 0; k < left.size(); k++) {
            const qint64 at = m_Sink->heardNs(qint64(k));
            if (at < hole + 100'000 || at >= hole + 10 * MS - 100'000) {
                continue;
            }
            const double expected = last * (1.0 - double(at - hole) / (10 * MS));
            QVERIFY2(std::abs(left[k] - expected) < 0.02 * last,
                     qPrintable(QString("%1 heard %2 ms into the hole, %3 expected").arg(left[k]).arg((at - hole) / 1e6).arg(expected)));
            QVERIFY(left[k] <= previous);
            previous = left[k];
            faded++;
        }
        QVERIFY2(faded > BLOCK - 20, qPrintable(QString::number(faded)));
        // Then block 301 ramped in from nothing: its first sample near 0,
        // its last its own value.
        // (The lowest about the hole's end: settle() leaves up to 0.15 ms.)
        float rampFirst = -1, rampLast = -1;
        for (size_t k = 0; k < left.size(); k++) {
            const qint64 at = m_Sink->heardNs(qint64(k));
            if (at >= hole + 9800'000 && at < hole + 10'300'000 && (rampFirst < 0 || left[k] < rampFirst)) {
                rampFirst = left[k];
            }
            if (at < hole + 20 * MS - 100'000) {
                rampLast = left[k];
            }
        }
        const double own301 = (1.0 + 1 * BLOCK + (BLOCK - 1)) / 32768.0;
        QVERIFY2(rampFirst >= 0 && rampFirst < 0.05 * own301, qPrintable(QString::number(rampFirst)));
        QVERIFY2(std::abs(rampLast - own301) < 0.05 * own301, qPrintable(QString("%1 not %2").arg(rampLast).arg(own301)));
        const std::vector<Heard> h = heard(host, hole - 100 * MS);
        std::vector<Heard> around;
        for (const Heard& x : h) {
            if (x.heardNs > hole + 100 * MS) {
                break;
            }
            // Block 301 comes in on a ramp after the concealment: its samples
            // are scaled, so what they decode to says nothing of when.
            if (x.heardNs >= hole + 10 * MS - 100'000 && x.heardNs < hole + 20 * MS + 100'000) {
                continue;
            }
            around.push_back(x);
        }
        QVERIFY(around.size() > size_t(15 * BLOCK));
        QVERIFY2(worst(around) < 2 * MS, qPrintable(QString("%1 ms off D").arg(worst(around) / 1e6)));
        QVERIFY(m_Session->overlayLines().contains("Sound: "));
    }

    void whenTheHostStopsTheMoonlightSoundTakesOver()
    {
        QVERIFY(begin());
        Moonlight moonlight(m_Writer);
        Host host(*m_Audio);
        host.start();
        QTRY_VERIFY_WITH_TIMEOUT(m_Writer->onHostSound(), 3000);
        QTest::qWait(1000);
        host.stop();
        const qint64 stopped = nowNs();
        // The receiver gives up on a silent host after kSilenceMs (silence
        // until then, as on Android); then Moonlight's sound plays.
        QTRY_VERIFY_WITH_TIMEOUT(!m_Writer->onHostSound(), audio::StrmQtAudio::kSilenceMs + 2000);
        QTest::qWait(D_MS + 500);
        const std::vector<float> left = m_Sink->left();
        int moonlightHeard = 0, silentGap = 0;
        for (size_t k = 0; k < left.size(); k++) {
            const qint64 at = m_Sink->heardNs(qint64(k));
            if (at > stopped + audio::StrmQtAudio::kSilenceMs * MS + D_MS * MS + 200 * MS) {
                moonlightHeard += std::abs(left[k] - MOONLIGHT) < 1e-4f;
                silentGap += left[k] == 0.0f;
            }
        }
        QVERIFY2(moonlightHeard > RATE / 10, qPrintable(QString::number(moonlightHeard)));
        QCOMPARE(silentGap, 0);
    }
};

int runHostSoundIntegrationTests(int argc, char** argv)
{
    HostSoundIntegrationTest t;
    return QTest::qExec(&t, argc, argv);
}

#include "tst_hostsound_integration.moc"
