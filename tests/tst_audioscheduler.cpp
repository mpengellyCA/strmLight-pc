#include "audioscheduler.h"
#include "certpin.h"
#include "fakeaudiohost.h"
#include "fakestrmqt.h"
#include "hostsound.h"
#include "javarandom.h"
#include "playtogether.h"
#include "presentedaudiosink.h"
#include "presentedtime.h"
#include "prefs.h"
#include "syncsession.h"
#include "videohold.h"
#include "idrwait.h"
#include "testutil.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QThread>
#include <QTemporaryDir>
#include <QTest>

#include <functional>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>

using namespace StrmQt;

#define NEAR(actual, expected, delta) \
    QVERIFY2(std::abs(double(actual) - double(expected)) <= (delta), \
             qPrintable(QString("expected %1, got %2").arg(double(expected), 0, 'f', 0).arg(double(actual), 0, 'f', 0)))

namespace {

constexpr qint64 MS = 1'000'000LL;
constexpr qint64 S = 1'000'000'000LL;
constexpr int RATE = 48000;
constexpr int CH = 2;
constexpr int PACKET = 240; // 5 ms

// A sink on the simulated clock: it plays RATE frames a second from its
// first write, each heard `latency` after it plays, and records when every
// frame was heard (by the frame's first-channel value; 0 is silence).
class FakeSink : public PresentedAudioSink
{
public:
    FakeSink(const qint64* clock, qint64 latency) : m_Clock(clock), m_Latency(latency) {}

    int rate() const override { return RATE; }
    int channels() const override { return CH; }

    int write(const float* pcm, int frames) override
    {
        update();
        if (!m_Started && *m_Clock >= m_StartsAt) {
            m_Started = true;
            m_StartedAt = *m_Clock;
            m_LastNow = *m_Clock;
        }
        for (int i = 0; i < frames; i++) {
            m_Values.push_back(pcm[i * CH]);
        }
        m_Written += frames;
        return frames;
    }

    qint64 playbackHead() override
    {
        update();
        return qint64(m_Played);
    }

    bool timestamp(qint64& framePosition, qint64& heardNs) override
    {
        update();
        if (!m_Started || *m_Clock - m_StartedAt < m_SilentForNs) {
            return false;
        }
        framePosition = qint64(m_Played);
        heardNs = *m_Clock + m_Latency - qint64((m_Played - double(framePosition)) * 1e9 / RATE);
        if (m_StampNoise) {
            heardNs += m_StampNoise();
        }
        return true;
    }

    int underruns() override { return m_Underruns; }
    void setMuted(bool muted) override { m_Mutes.push_back(muted); }
    QString route() override { return QStringLiteral("hdmi"); }

    // Its clock runs this many ppm fast (a real device's crystal).
    void setDriftPpm(double ppm) { m_DriftPpm = ppm; }
    // The output's own delay changes (another device in the chain).
    void setLatency(qint64 latency) { m_Latency = latency; }
    // Added to each timestamp's heard time (a jittery output).
    void setStampNoise(std::function<qint64()> noise) { m_StampNoise = std::move(noise); }
    // Takes nothing until local time t, as a stream that has not begun.
    void startsAt(qint64 t) { m_StartsAt = t; }
    qint64 written() const { return m_Written; }
    // No timestamp for this long after the first write, as a new stream.
    void silentFor(qint64 ns) { m_SilentForNs = ns; }

    // When each frame with this first-channel value was heard.
    struct Heard
    {
        float value;
        qint64 at;
    };
    const std::vector<Heard>& heard() const { return m_Heard; }
    const std::vector<bool>& mutes() const { return m_Mutes; }

private:
    void update()
    {
        if (!m_Started && m_Written > 0 && *m_Clock >= m_StartsAt) {
            // It begins by itself, as PipeWire's first cycle.
            m_Started = true;
            m_StartedAt = *m_Clock;
            m_LastNow = *m_Clock;
        }
        if (!m_Started) {
            return;
        }
        qint64 now = *m_Clock;
        if (now <= m_LastNow) {
            return;
        }
        double from = m_Played;
        double to = m_Played + double(now - m_LastNow) * playRate() / 1e9;
        if (to > double(m_Written)) {
            if (from < double(m_Written)) {
                m_Underruns++;
            }
            to = double(m_Written);
        }
        for (qint64 n = qint64(std::ceil(from)); double(n) < to; n++) {
            qint64 at = m_LastNow + qint64((double(n) - from) * 1e9 / playRate()) + m_Latency;
            m_Heard.push_back({m_Values[size_t(n)], at});
        }
        m_Played = to;
        m_LastNow = now;
    }

    double playRate() const { return RATE * (1 + m_DriftPpm / 1e6); }

    const qint64* m_Clock;
    double m_DriftPpm = 0;
    qint64 m_Latency;
    std::function<qint64()> m_StampNoise;
    qint64 m_SilentForNs = 0;
    qint64 m_StartsAt = 0;
    bool m_Started = false;
    qint64 m_StartedAt = 0;
    qint64 m_LastNow = 0;
    double m_Played = 0;
    qint64 m_Written = 0;
    int m_Underruns = 0;
    std::vector<float> m_Values;
    std::vector<Heard> m_Heard;
    std::vector<bool> m_Mutes;
};

QByteArray answerFor(int fromMs, int toMs, qint64 atHostNs, const char* more = "")
{
    return QString("{\"delayMs\":%2,\"tvs\":2,\"synced\":true,\"playing\":true%4,"
                   "\"move\":{\"fromMs\":%1,\"toMs\":%2,\"atHostNs\":\"%3\",\"ratePct\":3.0}}")
            .arg(fromMs).arg(toMs).arg(atHostNs).arg(more).toUtf8();
}

}

// The audio writer (AudioScheduler) against a simulated sink, host clock and
// stream: 5 ms packets captured on the host, arriving 3 ms later or up to
// 6 ms more, each frame's first-channel value its sample number from the
// stream's start (so when it is heard says when it was due).
class AudioSchedulerTest : public QObject
{
    Q_OBJECT

    TestIdentity m_Identity;
    std::unique_ptr<FakeStrmQt> m_Server;
    std::shared_ptr<std::atomic<qint64>> m_TogetherClock;
    std::unique_ptr<PlayTogether> m_Together;
    std::unique_ptr<AudioScheduler> m_Scheduler;
    std::unique_ptr<FakeSink> m_Sink;
    qint64 m_Now = 0;
    // The host's clock is this far ahead of this one.
    const qint64 H = 5 * S;
    // The host time of the stream's timestamp 0, and the fastest delivery.
    const qint64 kBaseHost = H + S;
    const qint64 kFastest = 3 * MS;
    qint64 m_NextTs = 0;
    JavaRandom m_Random{7};
    // Packets sent with no arrival time (concealed), from..to (ms of stream).
    qint64 m_ConcealFrom = -1;
    qint64 m_ConcealTo = -1;

    // The host's own sound: 10 ms blocks captured from kBaseHost on, frame n
    // of them heard as (n + 1) / 2^23 (under 1, so never taken for Moonlight's).
    std::unique_ptr<HostSound> m_Host;
    std::shared_ptr<std::atomic<bool>> m_HostPlaying;
    std::shared_ptr<std::atomic<bool>> m_HostStarting;
    // Blocks are sent from this local time on (-1: none).
    qint64 m_HostFrom = -1;
    qint64 m_NextBlock = 0;
    // Blocks from this one on are captured this much later (the host re-anchored).
    qint64 m_ShiftFrom = -1;
    qint64 m_ShiftNs = 0;
    // Blocks captured in [from, to) (local) come only at `to`, all at once.
    qint64 m_StallFrom = -1;
    qint64 m_StallTo = -1;

    static constexpr double kHostScale = 8388608.0;
    // A stream that starts with its group at D eases onto it from where its
    // first packet is heard, as Android's does (no join gate): some 7 s at
    // 3 %. A test of how it plays at D looks from this on.
    const qint64 kEased = 10 * S;
    // Eased onto D rather than jumped to it, a writer comes to rest inside
    // the 1 ms nudge deadband (MediaSchedule), not at 0; the host's sound,
    // trimmed, likewise: within that and a little.
    const qint64 kRestNs = 1200'000;

    qint64 hostCapture(qint64 block) const
    {
        return kBaseHost + block * 10 * MS + (m_ShiftFrom >= 0 && block >= m_ShiftFrom ? m_ShiftNs : 0);
    }

    void sendHostBlocks()
    {
        for (;;) {
            const qint64 captured = hostCapture(m_NextBlock);
            qint64 arrives = captured - H + kFastest;
            if (m_StallFrom >= 0 && arrives >= m_StallFrom && arrives < m_StallTo) {
                arrives = m_StallTo;
            }
            if (arrives > m_Now) {
                return;
            }
            std::vector<int32_t> pcm(480 * CH);
            for (int i = 0; i < 480; i++) {
                const int32_t v = int32_t((m_NextBlock * 480 + i + 1) << 8);
                pcm[size_t(i * CH)] = v;
                pcm[size_t(i * CH + 1)] = v;
            }
            m_Host->block(captured, pcm.data(), 480, RATE, CH, 16, arrives + H);
            m_NextBlock++;
        }
    }

    // As worstOff, for the host's frames (heard values under 1).
    std::pair<qint64, int> worstHostOff(const FakeSink& sink, qint64 from, int delayMs,
                                        qint64 to = std::numeric_limits<qint64>::max())
    {
        qint64 worst = 0;
        int count = 0;
        for (const FakeSink::Heard& h : sink.heard()) {
            if (h.at < from || h.at > to || h.value <= 0 || h.value >= 1) {
                continue;
            }
            const qint64 frame = std::llround(double(h.value) * kHostScale) - 1;
            const qint64 captured = hostCapture(frame / 480) + (frame % 480) * S / RATE;
            const qint64 due = captured + delayMs * MS - H;
            worst = std::max(worst, std::abs(h.at - due));
            count++;
        }
        return {worst, count};
    }

    // The largest step from one heard frame to the next between from and to.
    float largestStep(const FakeSink& sink, qint64 from, qint64 to)
    {
        float largest = 0;
        const FakeSink::Heard* before = nullptr;
        for (const FakeSink::Heard& h : sink.heard()) {
            if (h.at < from || h.at > to) {
                continue;
            }
            if (before) {
                largest = std::max(largest, std::abs(h.value - before->value));
            }
            before = &h;
        }
        return largest;
    }

    void useHostSound()
    {
        const qint64* now = &m_Now;
        m_Host = std::make_unique<HostSound>([now] { return *now; }, 60);
        m_HostPlaying = std::make_shared<std::atomic<bool>>(false);
        m_HostStarting = std::make_shared<std::atomic<bool>>(false);
        m_Host->setReceiver({[p = m_HostPlaying] { return p->load(); }, [s = m_HostStarting] { return s->load(); },
                             [] { return QString("the test's"); }});
        m_Scheduler->setHostSound(m_Host.get());
    }

    void answer(const QByteArray& json)
    {
        m_Server->setSyncAnswer(json);
        QVERIFY(m_Together->tick());
    }

    // Runs the stream until local time `until`, a millisecond at a time.
    void runUntil(qint64 until)
    {
        while (m_Now < until) {
            // Every packet captured by now that has arrived.
            for (;;) {
                qint64 captured = kBaseHost + m_NextTs * MS;
                qint64 delay = kFastest + (m_NextTs % 20 == 5 ? qint64(m_Random.nextDouble() * 6 * MS) : 0);
                qint64 arrives = captured - H + delay;
                if (arrives > m_Now) {
                    break;
                }
                std::vector<float> pcm(PACKET * CH);
                for (int i = 0; i < PACKET; i++) {
                    float value = float(m_NextTs * (RATE / 1000) + i + 1);
                    pcm[size_t(i * CH)] = value;
                    pcm[size_t(i * CH + 1)] = value;
                }
                bool concealed = m_NextTs >= m_ConcealFrom && m_NextTs < m_ConcealTo;
                m_Scheduler->arrived(pcm.data(), PACKET, m_NextTs, concealed ? 0 : arrives);
                m_NextTs += 5;
            }
            if (m_Host && m_HostFrom >= 0 && m_Now >= m_HostFrom) {
                sendHostBlocks();
            }
            for (int turn = 0; turn < 50 && m_Scheduler->pump() == 0; turn++) {
            }
            m_Now += MS;
            *m_TogetherClock = m_Now;
        }
    }

    // The most any frame heard on `sink` from local time `from` on is off
    // from its capture plus `delayMs` (on this clock); the count checked.
    std::pair<qint64, int> worstOff(const FakeSink& sink, qint64 from, int delayMs)
    {
        qint64 worst = 0;
        int count = 0;
        for (const FakeSink::Heard& h : sink.heard()) {
            // Moonlight's frames are 1 on (the host's own are under 1).
            if (h.at < from || h.value < 1) {
                continue;
            }
            qint64 sample = qint64(h.value) - 1;
            qint64 capturedEstimate = kBaseHost + kFastest + sample * S / RATE;
            qint64 due = capturedEstimate + delayMs * MS - H;
            worst = std::max(worst, std::abs(h.at - due));
            count++;
        }
        return {worst, count};
    }

    void makeScheduler()
    {
        const qint64 h = H;
        const qint64* now = &m_Now;
        m_Scheduler = std::make_unique<AudioScheduler>(
                m_Together.get(),
                [h]() {
                    ClockEstimate::Result r;
                    r.offsetNs = h;
                    r.samples = 20;
                    return std::optional<ClockEstimate::Result>(r);
                },
                [now]() { return *now; }, [](const QString&) { return 0; }, RATE, CH, PACKET);
        m_Sink = std::make_unique<FakeSink>(&m_Now, 20 * MS);
        m_Scheduler->setSink(m_Sink.get());
    }

    // Frames heard from local time `from` to `to` captured (host time) before `markHost`.
    int heardBefore(qint64 markHost, qint64 from, qint64 to)
    {
        int count = 0;
        for (const FakeSink::Heard& h : m_Sink->heard()) {
            if (h.at < from || h.at > to || h.value <= 0 || h.value >= 1) {
                continue;
            }
            const qint64 frame = std::llround(double(h.value) * kHostScale) - 1;
            if (hostCapture(frame / 480) + (frame % 480) * S / RATE < markHost) {
                count++;
            }
        }
        return count;
    }

    // Instant until `mark` (host), then synced with `jump`; the frames heard checked after it.
    void switchBackToSynced(bool jump)
    {
        useHostSound();
        answer(answerFor(300, 300, 0));
        QVERIFY(m_Together->setModeFromStream(ModeSwitch{false, 0, false}, std::nullopt));
        *m_HostPlaying = true;
        m_HostFrom = 0;
        runUntil(4 * S);
        QVERIFY(!m_Scheduler->playingAtD());
        const qint64 mark = 5 * S + H;
        QVERIFY(m_Together->setModeFromStream(ModeSwitch{true, mark, jump}, ModeSwitch{false, 0, false}));
        runUntil(9 * S);
        QVERIFY(m_Scheduler->playingAtD());
    }

    // The host capture time between frame n and n + 1 of pictureFrames (its frames are seen
    // 3 ms after their capture there, so half a frame on is clear of both).
    qint64 betweenFrames(int n) const { return kBaseHost - 2 * S + qint64(n) * 1500 * S / 90'000 + 8 * MS; }

    // On D (gliding onto it from the first frame), instant from frame 300 to 600, then synced
    // with `jump`, each switch told as the host does, before its frames; the dues of 900 frames.
    std::vector<std::pair<qint64, std::optional<qint64>>> pictureBackToSynced(bool jump)
    {
        hostSoundAtD();
        m_Together->setModeFromStream(ModeSwitch{false, betweenFrames(300), false}, ModeSwitch{true, 0, false});
        VideoHold hold(m_Together.get(), fakeClock());
        auto dues = pictureFrames(hold, 450);
        m_Together->setModeFromStream(ModeSwitch{true, betweenFrames(600), jump},
                                      ModeSwitch{false, betweenFrames(300), false});
        auto more = pictureFrames(hold, 900, 450);
        dues.insert(dues.end(), more.begin(), more.end());
        return dues;
    }

    void hostSoundAtD()
    {
        useHostSound();
        answer(answerFor(300, 300, 0));
        *m_HostPlaying = true;
        m_HostFrom = 0;
        runUntil(kEased + 8 * S);
        QVERIFY(m_Scheduler->onHostSound() && m_Scheduler->playingAtD());
    }

private slots:
    void initTestCase() { m_Identity = TestIdentity::make("StrmQt"); }

    void init()
    {
        m_Server = std::make_unique<FakeStrmQt>(m_Identity);
        QString token = m_Server->pairDevice();
        QString fingerprint = CertPin::fetch("127.0.0.1", m_Server->port(), 2000);
        m_Now = 100 * MS;
        m_TogetherClock = std::make_shared<std::atomic<qint64>>(m_Now);
        auto clock = m_TogetherClock;
        m_Together = std::make_unique<PlayTogether>("127.0.0.1", m_Server->port(), fingerprint, token,
                                                    []() { return 0; }, [clock]() { return clock->load(); });
        m_NextTs = 0;
        m_Random = JavaRandom(7);
        m_ConcealFrom = m_ConcealTo = -1;
        m_HostFrom = -1;
        m_NextBlock = 0;
        m_ShiftFrom = -1;
        m_ShiftNs = 0;
        m_StallFrom = m_StallTo = -1;
        makeScheduler();
    }

    void cleanup()
    {
        m_Scheduler.reset();
        m_Host.reset();
        m_Sink.reset();
        m_Together.reset();
        m_Server.reset();
    }

    void withNoMoveItPlaysAsSoonAsItCan()
    {
        answer(answerFor(0, 0, 0));
        runUntil(4 * S);
        QVERIFY(!m_Scheduler->playingAtD());
        // Heard soon after it arrived: the sink's 20 ms and what it holds.
        qint64 worst = 0;
        int count = 0;
        for (const FakeSink::Heard& h : m_Sink->heard()) {
            if (h.at < 2 * S || h.value <= 0) {
                continue;
            }
            qint64 sample = qint64(h.value) - 1;
            qint64 arrived = kBaseHost + sample * S / RATE - H;
            worst = std::max(worst, h.at - arrived);
            count++;
        }
        QVERIFY(count > 1000);
        QVERIFY2(worst < 100 * MS, qPrintable(QString("heard %1 ms after capture").arg(worst / 1e6)));
        QJsonObject report = QJsonDocument::fromJson(m_Together->reportJson()).object();
        QVERIFY(!m_Together->holding());
        QVERIFY(report.value("errorMs").isNull() || std::isnan(report.value("errorMs").toDouble(std::nan(""))));
    }

    void aMoveToDPlaysEachFrameAtCapturePlusD()
    {
        answer(answerFor(300, 300, 0));
        runUntil(kEased + 10 * S);
        QVERIFY(m_Scheduler->playingAtD());
        auto [worst, count] = worstOff(*m_Sink, kEased + 6 * S, 300);
        QVERIFY(count > 100'000);
        QVERIFY2(worst < MS, qPrintable(QString("%1 ms off D").arg(worst / 1e6)));
    }

    void lateByMoreThanTheJumpSkipsFrames()
    {
        answer(answerFor(300, 300, 0));
        runUntil(8 * S);
        int jumps = m_Scheduler->jumps();
        m_Sink->setLatency(60 * MS); // 40 ms later than it was
        runUntil(9 * S);
        // Skipped, a packet a turn, until under jumpMs: not 40 ms of nudges.
        QVERIFY(m_Scheduler->jumps() > jumps);
        QVERIFY2(std::abs(m_Scheduler->smoothedErrorMs()) < 20, qPrintable(QString::number(m_Scheduler->smoothedErrorMs())));
        // The rest (under 20 ms) by nudges, about 4 ms a second.
        runUntil(16 * S);
        auto [worst, count] = worstOff(*m_Sink, 14 * S, 300);
        QVERIFY(count > 50'000);
        QVERIFY2(worst < MS, qPrintable(QString("%1 ms off D").arg(worst / 1e6)));
    }

    void aStepUnderTheJumpSettlesInAboutTwoSeconds()
    {
        answer(answerFor(300, 300, 0));
        runUntil(8 * S);
        int jumps = m_Scheduler->jumps();
        m_Sink->setLatency(39 * MS); // 19 ms later: under jumpMs
        // The step is seen within about half a second (frame 0 follows two
        // readings in a row over 4 ms off), and nudged out up to 4 frames a
        // packet.
        runUntil(9500 * MS);
        auto [halfway, n1] = worstOff(*m_Sink, 9350 * MS, 300);
        QVERIFY2(halfway < 6 * MS, qPrintable(QString("%1 ms off 1.5 s after").arg(halfway / 1e6)));
        runUntil(10200 * MS);
        QCOMPARE(m_Scheduler->jumps(), jumps);
        auto [worst, count] = worstOff(*m_Sink, 10050 * MS, 300);
        QVERIFY(count > 5'000);
        QVERIFY2(worst < 1600'000, qPrintable(QString("%1 ms off 2.2 s after").arg(worst / 1e6)));
    }

    // The most frames skipped (or the most times one is repeated) in a row,
    // in what was heard from `from` on.
    static int longestSplice(const FakeSink& sink, qint64 from)
    {
        int longest = 0;
        int repeats = 0;
        float last = 0;
        for (const FakeSink::Heard& h : sink.heard()) {
            if (h.at < from || h.value <= 0) {
                last = 0;
                continue;
            }
            if (last > 0) {
                int step = int(std::lround(h.value - last));
                repeats = step == 0 ? repeats + 1 : 0;
                longest = std::max({longest, step - 1, repeats});
            }
            last = h.value;
        }
        return longest;
    }

    void aNudgeOfSeveralFramesIsSpreadThroughThePacket()
    {
        answer(answerFor(300, 300, 0));
        runUntil(kEased + 8 * S);
        m_Sink->setLatency(39 * MS); // late: frames left out
        runUntil(kEased + 11 * S);
        QCOMPARE(longestSplice(*m_Sink, kEased + 8 * S), 1);
        m_Sink->setLatency(21 * MS); // early: frames played again
        runUntil(kEased + 14 * S);
        QCOMPARE(longestSplice(*m_Sink, kEased + 11 * S), 1);
    }

    void anOddTimestampIsJitterNotAStep()
    {
        answer(answerFor(300, 300, 0));
        runUntil(kEased + 8 * S);
        // Every fifth reading 6 ms late, alone: not followed as a step.
        auto readings = std::make_shared<int>(0);
        m_Sink->setStampNoise([readings]() { return ++*readings % 5 == 0 ? 6 * MS : 0; });
        runUntil(kEased + 12 * S);
        auto [worst, count] = worstOff(*m_Sink, kEased + 8 * S, 300);
        QVERIFY(count > 50'000);
        QVERIFY2(worst < 1500'000, qPrintable(QString("%1 ms off D").arg(worst / 1e6)));
    }

    void theHostCanKeepNudgesToAFrameAPacket()
    {
        answer(answerFor(300, 300, 0, ",\"tunables\":{\"nudgeMaxFrames\":1}"));
        runUntil(8 * S);
        m_Sink->setLatency(39 * MS);
        // A frame a packet: about 4 ms a second, so still well off at 2 s.
        runUntil(10 * S);
        auto [worst, count] = worstOff(*m_Sink, 9850 * MS, 300);
        QVERIFY2(worst > 8 * MS, qPrintable(QString("%1 ms off 2 s after").arg(worst / 1e6)));
        // And settled all the same.
        runUntil(14 * S);
        auto [later, n] = worstOff(*m_Sink, 13850 * MS, 300);
        QVERIFY2(later < 1600'000, qPrintable(QString("%1 ms off 6 s after").arg(later / 1e6)));
    }

    void earlyByMoreThanTheJumpPlaysSilence()
    {
        m_Sink->setLatency(60 * MS);
        answer(answerFor(300, 300, 0));
        runUntil(8 * S);
        int jumps = m_Scheduler->jumps();
        m_Sink->setLatency(20 * MS); // 40 ms sooner
        runUntil(12 * S);
        QVERIFY(m_Scheduler->jumps() > jumps);
        auto [worst, count] = worstOff(*m_Sink, 10 * S, 300);
        QVERIFY(count > 50'000);
        QVERIFY2(worst < MS, qPrintable(QString("%1 ms off D").arg(worst / 1e6)));
    }

    void smallErrorsNudgeOneFrame()
    {
        answer(answerFor(300, 300, 0));
        runUntil(kEased + 8 * S);
        int jumps = m_Scheduler->jumps();
        int nudges = m_Scheduler->nudges();
        m_Sink->setLatency(25 * MS); // 5 ms later: under jumpMs
        runUntil(kEased + 17 * S);
        QCOMPARE(m_Scheduler->jumps(), jumps);
        // 5 ms is 240 frames, less the 1 ms deadband (MediaSchedule): about 190.
        QVERIFY2(m_Scheduler->nudges() - nudges >= 150,
                 qPrintable(QString("%1 nudges, error %2 ms").arg(m_Scheduler->nudges() - nudges).arg(m_Scheduler->smoothedErrorMs())));
        // Within the 1 ms deadband, and what frame 0's smoothing (a tenth of
        // each reading, 5 a second) has still to take in of the 5 ms.
        auto [worst, count] = worstOff(*m_Sink, kEased + 15 * S, 300);
        QVERIFY(count > 50'000);
        QVERIFY2(worst < 1200'000, qPrintable(QString("%1 ms off D").arg(worst / 1e6)));
    }

    void aGlideStretchesAndEndsSeamlessly()
    {
        answer(answerFor(300, 300, 0));
        runUntil(8 * S);
        int jumps = m_Scheduler->jumps();
        // From 300 to 400 ms at 3 %: 3.3 s of glide, from host time local 8 s.
        answer(answerFor(300, 400, 8 * S + H));
        runUntil(18 * S);
        QCOMPARE(m_Scheduler->jumps(), jumps); // glided, not jumped
        auto [worst, count] = worstOff(*m_Sink, 16 * S, 400);
        QVERIFY(count > 50'000);
        QVERIFY2(worst < MS, qPrintable(QString("%1 ms off D").arg(worst / 1e6)));
    }

    void theReportCarriesP50P95AndErrorOnceASecond()
    {
        answer(answerFor(300, 300, 0));
        runUntil(kEased + 12 * S);
        QJsonObject report = QJsonDocument::fromJson(m_Together->reportJson()).object();
        double p50 = report.value("p50Ms").toDouble(-1);
        double p95 = report.value("p95Ms").toDouble(-1);
        QVERIFY2(p50 > 20 && p95 >= p50, qPrintable(QString::fromUtf8(m_Together->reportJson())));
        // The sink's 20 ms, what is written ahead, the late packets: well under D.
        QVERIFY(p95 < 200);
        // Eased onto D, it comes to rest inside the 1 ms deadband, not at 0.
        QVERIFY(std::abs(report.value("errorMs").toDouble(99)) < kRestNs / 1e6);
        QCOMPARE(report.value("route").toString(), QString("hdmi"));
    }

    void aConcealedPacketDoesNotMoveTheBase()
    {
        answer(answerFor(300, 300, 0));
        // A second of lost packets, concealed (no arrival time), from 6 s in.
        m_ConcealFrom = 5000;
        m_ConcealTo = 6000;
        runUntil(kEased + 5800 * MS);
        int jumps = m_Scheduler->jumps();
        runUntil(kEased + 10 * S);
        QCOMPARE(m_Scheduler->jumps(), jumps);
        auto [worst, count] = worstOff(*m_Sink, kEased + 6 * S, 300);
        QVERIFY(count > 100'000);
        QVERIFY2(worst < MS, qPrintable(QString("%1 ms off D").arg(worst / 1e6)));
    }

    void aRebuiltSinkStaysAtD()
    {
        answer(answerFor(300, 300, 0));
        runUntil(8 * S);
        // The device went away and came back: a new sink, another latency,
        // and no timestamp for its first 300 ms.
        FakeSink second(&m_Now, 45 * MS);
        second.silentFor(300 * MS);
        m_Scheduler->setSink(&second);
        runUntil(16 * S);
        QVERIFY(m_Scheduler->playingAtD());
        // Silent and at D while it waits; muted until its first packet at D.
        QVERIFY(!second.mutes().empty());
        QCOMPARE(second.mutes().front(), true);
        QCOMPARE(second.mutes().back(), false);
        auto [worst, count] = worstOff(second, 14 * S, 300);
        QVERIFY(count > 50'000);
        QVERIFY2(worst < MS, qPrintable(QString("%1 ms off D").arg(worst / 1e6)));
        m_Scheduler->setSink(m_Sink.get());
    }

    void aPlayerComingToDIsHeldOnlyUntilItDecides()
    {
        answer(answerFor(300, 300, 0));
        runUntil(10 * S);
        // Held while undecided (its floor not measured yet), let go at its
        // first packet at D: never a joiner, it eases onto D heard all the way.
        const std::vector<bool>& mutes = m_Sink->mutes();
        QVERIFY(std::find(mutes.begin(), mutes.end(), true) != mutes.end());
        QCOMPARE(mutes.back(), false);
        QVERIFY(!m_Together->holding());
    }

    void stoppingEndsTheWriterAndClearsThePlan()
    {
        answer(answerFor(300, 300, 0));
        runUntil(8 * S);
        QVERIFY(m_Together->plan());
        // On its own thread (the clock stands still: it writes silence at D, a chunk a turn).
        m_Scheduler->start();
        QTest::qWait(50);
        m_Scheduler->stop();
        QVERIFY(!m_Together->plan());
        // Nothing after stop() puts one back.
        QCOMPARE(m_Scheduler->pump(), -1);
        QVERIFY(!m_Together->plan());
    }

    // --- Found in review ---

    void aSinkNotYetPlayingIsFilledOnlyAhead()
    {
        answer(answerFor(300, 300, 0));
        m_Sink->startsAt(m_Now + 500 * MS);
        runUntil(m_Now + 400 * MS);
        // Silence until the stream begins, but no more than the writer keeps ahead.
        QVERIFY2(m_Sink->written() <= RATE / 10, qPrintable(QString::number(m_Sink->written())));
        runUntil(kEased + 8 * S);
        auto [worst, count] = worstOff(*m_Sink, kEased + 6 * S, 300);
        QVERIFY(count > 1000);
        QVERIFY2(worst < 2 * MS, qPrintable(QString::number(worst)));
    }

    void asSoonAsItCanAStalledSinkDropsSoundRatherThanFallBehind()
    {
        // The first packet arrives at about 1 s; the output takes nothing until 2 s.
        m_Sink->startsAt(2 * S);
        runUntil(1900 * MS);
        QVERIFY2(m_Sink->written() <= RATE / 10, qPrintable(QString::number(m_Sink->written())));
        runUntil(4 * S);
        // Once it plays, what is heard is recent: well under the second it stalled.
        auto [worst, count] = worstOff(*m_Sink, 3500 * MS, 0);
        QVERIFY(count > 1000);
        QVERIFY2(worst < 150 * MS, qPrintable(QString::number(worst)));
    }

    void theWriterSleepsWhileAheadAtD()
    {
        answer(answerFor(300, 300, 0));
        runUntil(8 * S);
        // Packets waiting, as at D there always are, and nothing due for a while.
        std::vector<float> pcm(PACKET * CH, 0.0f);
        for (int i = 0; i < 10; i++) {
            m_Scheduler->arrived(pcm.data(), PACKET, m_NextTs, m_Now);
            m_NextTs += 5;
        }
        m_Scheduler->start();
        QThread::msleep(200);
        m_Scheduler->stop();
        QVERIFY2(m_Scheduler->writerTurns() < 150, qPrintable(QString::number(m_Scheduler->writerTurns())));
    }

    void aRebuiltSinkReportsNoOldError()
    {
        answer(answerFor(300, 300, 0));
        runUntil(8 * S);
        // The output's delay grows by 6 ms: an error under a jump, nudged out slowly.
        m_Sink->setLatency(26 * MS);
        runUntil(8500 * MS);
        QVERIFY(std::abs(m_Scheduler->smoothedErrorMs()) > 1.0);
        auto rebuilt = std::make_unique<FakeSink>(&m_Now, 20 * MS);
        m_Scheduler->setSink(rebuilt.get());
        m_Sink.swap(rebuilt);
        runUntil(m_Now + MS);
        QCOMPARE(m_Scheduler->smoothedErrorMs(), 0.0);
        // The first report after it carries none of the old sink's error.
        QJsonObject report = QJsonDocument::fromJson(m_Together->reportJson()).object();
        QVERIFY2(std::abs(report.value("errorMs").toDouble()) < 0.5, m_Together->reportJson().constData());
        m_Scheduler->setSink(m_Sink.get());
        m_Scheduler->setSink(nullptr);
    }

    void aSessionWhoseSoundIsNotTogetherHoldsNoPicture()
    {
        auto together = std::shared_ptr<PlayTogether>(std::move(m_Together));
        m_Scheduler.reset();
        SyncSession session(together, []() { return std::optional<ClockEstimate::Result>(); }, []() { return qint64(0); });
        std::shared_ptr<AudioScheduler> audio = session.audioFor(RATE, CH, PACKET);
        session.soundNotTogether();
        QVERIFY(!together->plan());
        // A new writer if it comes back.
        QVERIFY(session.audioFor(RATE, CH, PACKET) != audio);
    }

    void afterANeedIdrOnlyAnIdrIsAdmitted()
    {
        IdrWait wait;
        QVERIFY(wait.admit(false));
        QVERIFY(wait.needIdr());  // asked for once
        QVERIFY(!wait.needIdr()); // not again while waiting
        QVERIFY(!wait.admit(false));
        QVERIFY(!wait.admit(false));
        QVERIFY(wait.admit(true));
        QVERIFY(wait.admit(false));
        QVERIFY(wait.needIdr());
    }

    void aStreamThatStopsCyclingHasStalled()
    {
        QVERIFY(!PresentedTime::stalled(0, 10 * S));             // never cycled
        QVERIFY(!PresentedTime::stalled(S, S + 400 * MS));
        QVERIFY(PresentedTime::stalled(S, S + 600 * MS));
    }

    // --- SyncSession ---

    void noTimePortIsNoSyncSession()
    {
        QTemporaryDir dir;
        QSettings settings(dir.filePath("strmlight.conf"), QSettings::IniFormat);
        Prefs prefs(&settings);
        prefs.setRemotePairing("127.0.0.1", m_Server->port(), "tok", "ab");
        QVERIFY(!SyncSession::forStream(prefs, 0));
        prefs.setTimePort(70000);
        QVERIFY(!SyncSession::forStream(prefs, 0));
    }

    void aSyncSessionStartsTheClockAndStopsEverything()
    {
        QTemporaryDir dir;
        QSettings settings(dir.filePath("strmlight.conf"), QSettings::IniFormat);
        Prefs prefs(&settings);
        QString token = m_Server->pairDevice();
        prefs.setRemotePairing("127.0.0.1", m_Server->port(), token, CertPin::fetch("127.0.0.1", m_Server->port(), 2000));
        prefs.setTimePort(m_Server->startTimeService(3 * S));
        std::shared_ptr<SyncSession> session = SyncSession::forStream(prefs, 0);
        QVERIFY(session);
        QVERIFY(!SyncSession::active());
        QVERIFY(session->start());
        QCOMPARE(SyncSession::active(), session);
        // The host's clock is found over UDP.
        QTRY_VERIFY_WITH_TIMEOUT(session->hostClock().has_value(), 5000);
        QVERIFY(std::abs(session->hostClock()->offsetNs - 3 * S) < 50 * MS);
        // One audio writer while the format stays; a new one for another.
        std::shared_ptr<AudioScheduler> audio = session->audioFor(RATE, 2, PACKET);
        QVERIFY(audio);
        QCOMPARE(session->audioFor(RATE, 2, PACKET), audio);
        QVERIFY(session->audioFor(RATE, 6, PACKET) != audio);
        QVERIFY(session->overlayLines().contains("StrmQt clock"));
        session->stop();
        QVERIFY(!SyncSession::active());
        QVERIFY(!session->audioFor(RATE, 2, PACKET));
    }

    void withNoHostSettingsTheLocalOffsetIsReadLive()
    {
        QTemporaryDir dir;
        QSettings settings(dir.filePath("strmlight.conf"), QSettings::IniFormat);
        Prefs prefs(&settings);
        prefs.setRemotePairing("127.0.0.1", m_Server->port(), "tok", "ab");
        prefs.setTimePort(9);
        prefs.setSoundOffsetMs(35);
        std::shared_ptr<SyncSession> session = SyncSession::forStream(prefs, 0);
        QVERIFY(session);
        QCOMPARE(session->together()->offsetMsFor("hdmi"), 35);
        QCOMPARE(session->together()->offsetMsFor("bt"), 35);
        // Settings changes it while the stream runs: used at once.
        session->setLocalOffsetMs(-10);
        QCOMPARE(session->together()->offsetMsFor("bt"), -10);
    }

    // --- Every change of timing glides (Android 0.9.5-rc2..rc4) ---

    void aPlayerComingToDEasesOntoTheLineNotJumps()
    {
        // Heard as soon as it can first (its floor measured), then the group's D appears.
        answer("{\"delayMs\":0,\"tvs\":1,\"synced\":true,\"playing\":true}");
        runUntil(4 * S);
        QVERIFY(!m_Scheduler->playingAtD());
        const int jumps = m_Scheduler->jumps();
        answer(answerFor(300, 300, 0));
        runUntil(5 * S);
        QVERIFY(m_Scheduler->playingAtD());
        // No jump onto the line: an ease from where it was heard, slowed by the stretch.
        std::shared_ptr<const GlidePlan> plan = m_Together->plan();
        QVERIFY(plan && plan->ease);
        QVERIFY2(plan->ease->fromMs() < -150 && plan->ease->fromMs() > -300,
                 qPrintable(QString::number(plan->ease->fromMs())));
        QCOMPARE(plan->ease->toMs(), 0);
        // At most one step, up to what playing at D needs (this PC's output
        // buffer is short: as soon as it can is heard sooner than that).
        QVERIFY2(m_Scheduler->jumps() <= jumps + 1, qPrintable(QString::number(m_Scheduler->jumps() - jumps)));
        const int entered = m_Scheduler->jumps();
        runUntil(6 * S);
        QVERIFY2(m_Together->reportJson().contains("\"mode\":\"easing\""), m_Together->reportJson().constData());
        // Eased in (some 7 s at 3 %): on the line, the ease gone, with no jump on the way.
        runUntil(18 * S);
        QCOMPARE(m_Scheduler->jumps(), entered);
        QVERIFY(!m_Together->plan()->ease);
        auto [worst, count] = worstOff(*m_Sink, 16 * S, 300);
        QVERIFY(count > 50'000);
        QVERIFY2(worst < kRestNs, qPrintable(QString("%1 ms off D").arg(worst / 1e6)));
        QVERIFY2(m_Together->reportJson().contains("\"mode\":\"atD\""), m_Together->reportJson().constData());
    }

    void droppedToSoloItGlidesDownNotJumps()
    {
        answer(answerFor(300, 300, 0));
        runUntil(20 * S);
        QVERIFY(m_Scheduler->playingAtD());
        const int jumps = m_Scheduler->jumps();
        // Switched off (an older host's way, {0,0,0}): down to its floor at the glide rate.
        answer("{\"delayMs\":0,\"tvs\":2,\"synced\":false,\"playing\":true}");
        runUntil(21 * S);
        std::shared_ptr<const GlidePlan> plan = m_Together->plan();
        QVERIFY(plan && plan->scheduled);
        QVERIFY2(plan->move.fromMs() >= 299 && plan->move.fromMs() <= 300, qPrintable(QString::number(plan->move.fromMs())));
        QCOMPARE(plan->move.toMs(), 0);
        QVERIFY(!plan->prev);
        QVERIFY2(m_Together->reportJson().contains("\"mode\":\"down\""), m_Together->reportJson().constData());
        QCOMPARE(m_Scheduler->jumps(), jumps);
        // At its floor some 9 s on: as soon as it can, still with no jump.
        runUntil(34 * S);
        QVERIFY(!m_Scheduler->playingAtD());
        QCOMPARE(m_Scheduler->jumps(), jumps);
        runUntil(37 * S);
        QVERIFY2(m_Together->reportJson().contains("\"mode\":\"asSoon\""), m_Together->reportJson().constData());
    }

    void aloneAndPlayingThePictureWaitsForTheSound()
    {
        answer("{\"delayMs\":0,\"tvs\":1,\"synced\":true,\"playing\":true}");
        runUntil(4 * S);
        QVERIFY(!m_Scheduler->playingAtD());
        // The sound's own delay, capture to heard: what the picture waits.
        const qint64 lip = m_Together->lipSyncNs();
        QVERIFY2(lip > 15 * MS && lip < 60 * MS, qPrintable(QString::number(lip / 1e6)));
        QVERIFY2(m_Together->reportJson().contains("\"av\":{\"mode\":\"asSoon\",\"soundMs\":"),
                 m_Together->reportJson().constData());
        // In the menus (nothing plays) the picture shows at once; the figure is still the player's own.
        answer("{\"delayMs\":0,\"tvs\":1,\"synced\":true,\"playing\":false}");
        QCOMPARE(m_Together->lipSyncNs(), 0LL);
        QCOMPARE(m_Together->ownSoundNs(), lip);
        // At D the plan holds the picture: the figure goes.
        answer(answerFor(300, 300, 0));
        runUntil(6 * S);
        QVERIFY(m_Scheduler->playingAtD());
        QCOMPARE(m_Together->ownSoundNs(), 0LL);
        // A stopped writer leaves nothing behind for the picture or the report.
        m_Scheduler->stop();
        QVERIFY(!m_Together->reportJson().contains("\"av\""));
    }

    void theHostsSoundEasingOntoDIsSettling()
    {
        useHostSound();
        *m_HostPlaying = true;
        m_HostFrom = 0;
        answer("{\"delayMs\":0,\"tvs\":1,\"synced\":true,\"playing\":true}");
        runUntil(4 * S);
        QVERIFY(m_Scheduler->onHostSound());
        QVERIFY(!m_Host->settling());
        answer(answerFor(300, 300, 0));
        runUntil(5 * S);
        // Easing onto D: the receiver waits for a block as long as it could still come.
        QVERIFY(m_Scheduler->playingAtD());
        QVERIFY(m_Host->settling());
        runUntil(18 * S);
        QVERIFY(!m_Together->plan()->ease);
        QVERIFY(!m_Host->settling());
    }

    void atItsFloorUnderARisingLineTheHostsSoundIsSettling()
    {
        // A start (Android 0.9.5-rc5): the line rises from 0 at 3 % while it is
        // under this player's floor, which plays at its floor, the delay it
        // gives the receiver about the blocks' own arrival: settling, so a
        // block is concealed only once it could have come.
        useHostSound();
        *m_HostPlaying = true;
        m_HostFrom = 0;
        answer(answerFor(0, 300, H + 2 * S));
        runUntil(4 * S);
        QVERIFY(m_Scheduler->onHostSound());
        QVERIFY(m_Scheduler->playingAtD());
        QVERIFY(m_Host->settling());
        // The line well over its floor (300 ms some 10 s on), no ease: not settling.
        runUntil(14 * S);
        QVERIFY(!m_Together->plan()->ease);
        QVERIFY(!m_Host->settling());
        QCOMPARE(m_Scheduler->pastDue(), 0);
    }

    void aSyncSessionSubscribesToTheHostsSound()
    {
        FakeAudioHost host;
        m_Server->setAudioHost([&host] { return host.subscribe(); });
        QTemporaryDir dir;
        QSettings settings(dir.filePath("strmlight.conf"), QSettings::IniFormat);
        Prefs prefs(&settings);
        QString token = m_Server->pairDevice();
        prefs.setRemotePairing("127.0.0.1", m_Server->port(), token, CertPin::fetch("127.0.0.1", m_Server->port(), 2000));
        prefs.setTimePort(m_Server->startTimeService(3 * S));
        std::shared_ptr<SyncSession> session = SyncSession::forStream(prefs, 0);
        QVERIFY(session);
        QVERIFY(session->start());
        // Stereo 48 kHz, as every sink plays it.
        QTRY_COMPARE_WITH_TIMEOUT(m_Server->audioBodies().size(), 1, 5000);
        QVERIFY(m_Server->audioBodies()[0].contains("\"rates\":[48000],\"channels\":2"));
        QVERIFY(host.hello());
        QTRY_VERIFY_WITH_TIMEOUT(session->overlayLines().contains("Sound: Moonlight's sound (waiting for StrmQt's sound)"),
                                 5000);
        session->stop();
        // The HostSound outlives the receiver: it says so, and asks nothing of it.
        QVERIFY2(session->overlayLines().contains("Sound: Moonlight's sound (StrmQt's sound did not start)"),
                 qPrintable(session->overlayLines()));
        // Its hellos stop with the stream.
        while (host.hello(0)) {
        }
        QVERIFY(!host.hello(1500));
        m_Server->setAudioHost(nullptr);
    }

    void onlyOneSessionIsActive()
    {
        auto make = [this]() {
            auto together = std::shared_ptr<PlayTogether>(std::move(m_Together));
            return std::make_shared<SyncSession>(together, []() { return std::optional<ClockEstimate::Result>(); },
                                                 []() { return qint64(0); });
        };
        m_Scheduler.reset();
        std::shared_ptr<SyncSession> a = make();
        init(); // another PlayTogether for b
        m_Scheduler.reset();
        std::shared_ptr<SyncSession> b = make();
        a->start();
        QCOMPARE(SyncSession::active(), a);
        b->start();
        QCOMPARE(SyncSession::active(), b);
        a->stop();
        QCOMPARE(SyncSession::active(), b);
        b.reset(); // destroyed: stopped, and no longer active
        QVERIFY(!SyncSession::active());
    }

    void thePictureFlagIsRaisedOnce()
    {
        auto together = std::shared_ptr<PlayTogether>(std::move(m_Together));
        m_Scheduler.reset();
        SyncSession session(together, []() { return std::optional<ClockEstimate::Result>(); }, []() { return qint64(0); });
        QVERIFY(together->reportJson().contains("\"picture\":false"));
        session.picture();
        session.picture();
        QVERIFY(together->reportJson().contains("\"picture\":true"));
    }

    // --- VideoHold ---

    VideoHold::HostClockFn fakeClock() const
    {
        const qint64 h = H;
        return [h]() {
            ClockEstimate::Result r;
            r.offsetNs = h;
            r.samples = 20;
            return std::optional<ClockEstimate::Result>(r);
        };
    }

    // 60 fps from a 90 kHz clock that began 2 s before the host's base, each
    // frame 3 ms on its way, every 7th 4 ms more: arrived, then each asked
    // for in turn, as the queue does. Returns {captured, due} per frame.
    std::vector<std::pair<qint64, std::optional<qint64>>> pictureFrames(VideoHold& hold, int count, int first = 0)
    {
        const qint64 videoBase = kBaseHost - 2 * S;
        qint64 now = 0;
        std::vector<std::pair<qint64, qint64>> frames; // rtpNs, captured on the host
        for (int n = first; n < count; n++) {
            uint32_t rtp = uint32_t(qint64(n) * 1500);
            qint64 captured = videoBase + qint64(n) * 1500 * S / 90'000;
            now = captured - H + 3 * MS + (n % 7 == 3 ? 4 * MS : 0);
            frames.push_back({hold.arrived(rtp, n, now), captured});
        }
        std::vector<std::pair<qint64, std::optional<qint64>>> dues;
        for (auto [rtpNs, captured] : frames) {
            dues.push_back({captured, hold.dueNs(rtpNs, now)});
        }
        return dues;
    }

    // The most the picture's delay moves from one frame to the next (ns;
    // a frame shown as soon as it can is at 0).
    qint64 largestPictureStep(const std::vector<std::pair<qint64, std::optional<qint64>>>& dues)
    {
        qint64 largest = 0;
        std::optional<qint64> before;
        for (auto [captured, due] : dues) {
            const qint64 delay = due ? *due - (captured + 3 * MS - H) : 0;
            if (before) {
                largest = std::max(largest, std::abs(delay - *before));
            }
            before = delay;
        }
        return largest;
    }

    void thePictureGlidesOntoCapturePlusD()
    {
        answer(answerFor(300, 300, 0));
        runUntil(kEased + 8 * S);
        QVERIFY(m_Together->plan() && m_Together->plan()->scheduled);
        VideoHold hold(m_Together.get(), fakeClock());
        // 15 s of frames: from as soon as it can onto D at 4.5 % (the sound's
        // 3 % with PictureGlide's margin), some 7 s, never a jump.
        auto dues = pictureFrames(hold, 900);
        QVERIFY(!dues.front().second);
        const qint64 most = std::llround(1500.0 * S / 90'000 * 0.045) + 10'000;
        QVERIFY2(largestPictureStep(dues) <= most, qPrintable(QString::number(largestPictureStep(dues))));
        for (size_t n = 600; n < dues.size(); n++) {
            auto [captured, due] = dues[n];
            QVERIFY(due);
            // Its capture (and the fastest delivery, as the sound's) plus D, on this clock.
            NEAR(*due, captured + 3 * MS + 300 * MS - H, 1000);
        }
    }

    void aloneThePictureGlidesOntoItsSoundsDelayWhileSomethingPlays()
    {
        answer("{\"delayMs\":0,\"tvs\":1,\"synced\":true,\"playing\":true}");
        runUntil(4 * S);
        const qint64 lip = m_Together->lipSyncNs();
        QVERIFY(lip > 0);
        VideoHold hold(m_Together.get(), fakeClock());
        auto dues = pictureFrames(hold, 300);
        QVERIFY(!dues.front().second);
        for (size_t n = 200; n < dues.size(); n++) {
            auto [captured, due] = dues[n];
            QVERIFY(due);
            NEAR(*due, captured + 3 * MS + lip - H, 1000);
        }
        // Said in the report: where the picture is and where it is going.
        hold.report(5 * S);
        const QJsonObject av = QJsonDocument::fromJson(m_Together->reportJson()).object().value("av").toObject();
        QCOMPARE(av.value("pictureTargetMs").toDouble(-1), double(std::llround(lip / 1e5)) / 10);
        QCOMPARE(av.value("pictureMs").toDouble(-1), double(std::llround(lip / 1e5)) / 10);
    }

    void askedAgainForAFrameThePictureDoesNotMoveOn()
    {
        answer(answerFor(300, 300, 0));
        runUntil(kEased + 8 * S);
        VideoHold hold(m_Together.get(), fakeClock());
        auto dues = pictureFrames(hold, 120);
        // The queue asks for its front frame many times, the renderer again
        // once decoded: the same answer, and the glide stepped once.
        const qint64 rtp = MediaSchedule::videoNs(119 * 1500);
        const qint64 now = kBaseHost - 2 * S + 2 * S - H;
        QCOMPARE(hold.dueNs(rtp, now), dues.back().second);
        QCOMPARE(hold.dueNs(rtp, now), dues.back().second);
        QCOMPARE(hold.dueNs(MediaSchedule::videoNs(118 * 1500), now), dues[118].second);
        // The next frame moves on by one frame's step only.
        auto next = hold.dueNs(MediaSchedule::videoNs(120 * 1500), now);
        QVERIFY(next && dues.back().second);
        const qint64 frameNs = 1500 * S / 90'000;
        QVERIFY2(std::abs(*next - *dues.back().second - frameNs) <= std::llround(frameNs * 0.045) + 10'000,
                 qPrintable(QString::number(*next - *dues.back().second)));
    }

    void anOldFrameAskedForAgainDoesNotStepThePicture()
    {
        answer(answerFor(300, 300, 0));
        runUntil(kEased + 8 * S);
        VideoHold hold(m_Together.get(), fakeClock());
        auto dues = pictureFrames(hold, 60);
        const qint64 now = kBaseHost - H;
        // Frame 10 has long left the memo: given the delay as it stands, not a step.
        hold.dueNs(MediaSchedule::videoNs(10 * 1500), now);
        auto next = hold.dueNs(MediaSchedule::videoNs(60 * 1500), now);
        QVERIFY(next && dues.back().second);
        const qint64 frameNs = 1500 * S / 90'000;
        QVERIFY2(std::abs(*next - *dues.back().second - frameNs) <= std::llround(frameNs * 0.045) + 10'000,
                 qPrintable(QString::number(*next - *dues.back().second - frameNs)));
    }

    // --- The picture under the host's instant/synced switches (Android 0.9.5-rc6) ---

    // At D on the host's own sound: the picture's modes are the sound's.
    void anInstantFrameIsShownAtOnce()
    {
        hostSoundAtD();
        QVERIFY(m_Together->setModeFromStream(ModeSwitch{false, betweenFrames(700), false}, ModeSwitch{true, 0, false}));
        VideoHold hold(m_Together.get(), fakeClock());
        auto dues = pictureFrames(hold, 900);
        // Synced before the mark: on D as today.
        for (int n = 600; n <= 700; n++) {
            QVERIFY(dues[size_t(n)].second);
            NEAR(*dues[size_t(n)].second, dues[size_t(n)].first + 3 * MS + 300 * MS - H, 1000);
        }
        // From it, at once: no glide down.
        for (int n = 701; n < 900; n++) {
            QVERIFY2(!dues[size_t(n)].second, qPrintable(QString::number(n)));
        }
    }

    void aSwitchToSyncedThatSaysJumpPutsThePictureOnDAtOnce()
    {
        auto dues = pictureBackToSynced(true);
        // Gliding onto D before the instant switch (some 200 ms on by frame 300), then at once.
        QVERIFY(dues[300].second);
        QVERIFY(*dues[300].second > dues[300].first + 3 * MS + 150 * MS - H);
        QVERIFY(!dues[301].second);
        QVERIFY(!dues[450].second);
        for (int n = 601; n < 900; n++) {
            QVERIFY2(dues[size_t(n)].second, qPrintable(QString::number(n)));
            NEAR(*dues[size_t(n)].second, dues[size_t(n)].first + 3 * MS + 300 * MS - H, 1000);
        }
    }

    void aSwitchToSyncedThatSaysEaseGlidesThePicture()
    {
        auto dues = pictureBackToSynced(false);
        // Glided on from 0, where the instant frames left it, at 4.5 %: well under D.
        QVERIFY(dues[620].second);
        QVERIFY(*dues[620].second < dues[620].first + 3 * MS + 50 * MS - H);
    }

    void aPictureWhoseSoundPassesThroughDoesNotJump()
    {
        m_Together->setSoundPassing(true);
        auto dues = pictureBackToSynced(true);
        QVERIFY(dues[620].second);
        QVERIFY(*dues[620].second < dues[620].first + 3 * MS + 50 * MS - H);
    }

    void aSwitchToInstantReleasesTheQueuedPicture()
    {
        hostSoundAtD();
        VideoHold hold(m_Together.get(), fakeClock());
        auto dues = pictureFrames(hold, 120);
        const qint64 now = kBaseHost - H;
        const auto rtp = [](int n) { return MediaSchedule::videoNs(qint64(n) * 1500); };
        QVERIFY(dues[100].second);
        // No modes: nothing released.
        QVERIFY(!hold.releaseQueued(rtp(100), rtp(119), now));
        m_Together->setModeFromStream(ModeSwitch{false, betweenFrames(110), false}, ModeSwitch{true, 0, false});
        // The head before the mark and the newest after it: the queue goes at once, and is not
        // held again once decoded (the frames asked for again have no due).
        QVERIFY(!hold.releaseQueued(rtp(100), rtp(110), now));
        QVERIFY(hold.releaseQueued(rtp(100), rtp(119), now));
        QVERIFY(!hold.dueNs(rtp(100), now));
        QVERIFY(!hold.dueNs(rtp(105), now));
        QVERIFY(!hold.dueNs(rtp(119), now));
    }

    void onMoonlightsSoundThePictureKeepsToItsSound()
    {
        // The host's modes are its own sound's: with Moonlight's playing at D, the picture stays
        // on D with it, not instant D ahead of it.
        answer(answerFor(300, 300, 0));
        runUntil(kEased + 8 * S);
        QVERIFY(!m_Scheduler->onHostSound() && m_Scheduler->playingAtD());
        m_Together->setModeFromStream(ModeSwitch{false, 0, false}, std::nullopt);
        VideoHold hold(m_Together.get(), fakeClock());
        auto dues = pictureFrames(hold, 900);
        for (int n = 600; n < 900; n++) {
            QVERIFY2(dues[size_t(n)].second, qPrintable(QString::number(n)));
            NEAR(*dues[size_t(n)].second, dues[size_t(n)].first + 3 * MS + 300 * MS - H, 1000);
        }
        QVERIFY(!hold.releaseQueued(MediaSchedule::videoNs(0), MediaSchedule::videoNs(899 * 1500), kBaseHost - H));
    }

    void aStoppedPictureSaysNothingOfItself()
    {
        answer("{\"delayMs\":0,\"tvs\":1,\"synced\":true,\"playing\":true}");
        runUntil(4 * S);
        VideoHold hold(m_Together.get(), fakeClock());
        pictureFrames(hold, 30);
        hold.report(5 * S);
        QVERIFY(m_Together->reportJson().contains("\"pictureMs\""));
        hold.stop();
        QVERIFY(!m_Together->reportJson().contains("\"pictureMs\""));
    }

    void aWriterWithNoSinkIsNotSettling()
    {
        useHostSound();
        *m_HostPlaying = true;
        m_HostFrom = 0;
        answer("{\"delayMs\":0,\"tvs\":1,\"synced\":true,\"playing\":true}");
        runUntil(4 * S);
        answer(answerFor(300, 300, 0));
        runUntil(5 * S);
        QVERIFY(m_Host->settling());
        // The sink goes (an output change): nothing is played, nothing settles.
        m_Scheduler->setSink(nullptr);
        runUntil(5200 * MS);
        QVERIFY(!m_Host->settling());
        QVERIFY(!m_Together->reportJson().contains("\"mode\":\"easing\""));
    }


    void withNoPlanFramesGoAtOnce()
    {
        VideoHold hold(m_Together.get(), fakeClock());
        for (int n = 0; n < 120; n++) {
            hold.arrived(uint32_t(n * 1500), n, S + n * 16 * MS);
        }
        QVERIFY(!hold.dueNs(MediaSchedule::videoNs(1500), 3 * S));
        // As soon as it can (no D): no plan at D either.
        answer(answerFor(0, 0, 0));
        runUntil(4 * S);
        QVERIFY(!hold.dueNs(MediaSchedule::videoNs(1500), 3 * S));
    }

    void aFrameIsDueOnceAQuarterSecondOfFramesHasArrived()
    {
        answer(answerFor(300, 300, 0));
        runUntil(8 * S);
        VideoHold hold(m_Together.get(), fakeClock());
        qint64 now = 0;
        for (int n = 0; n < VideoHold::kMinFrames; n++) {
            now = 9 * S + qint64(n) * 16'666'667LL;
            QVERIFY(!hold.dueNs(MediaSchedule::videoNs(n * 1500), now) || n == VideoHold::kMinFrames - 1);
            hold.arrived(uint32_t(n * 1500), n, now);
        }
        // 15 frames, a quarter second at 60 fps: before the sound is at D.
        // The first frame timed starts the picture's glide (at 0, as soon as
        // it can); the next is held a little.
        QCOMPARE(VideoHold::kMinFrames, 15);
        QVERIFY(!hold.dueNs(MediaSchedule::videoNs(0), now));
        QVERIFY(hold.dueNs(MediaSchedule::videoNs(1500), now));
    }

    void withTheSoundAtDAFrameIsHeldUntilThePictureHasItsBase()
    {
        VideoHold hold(m_Together.get(), fakeClock());
        hold.arrived(0, 0, 3 * S);
        // No plan: nothing waits.
        QVERIFY(!hold.waitsForBase(3 * S));
        answer(answerFor(300, 300, 0));
        runUntil(8 * S);
        // The sound at D, the picture's base not yet known: held, not shown ahead.
        QVERIFY(hold.waitsForBase(8 * S));
        for (int n = 1; n < VideoHold::kMinFrames; n++) {
            hold.arrived(uint32_t(n * 1500), n, 8 * S + qint64(n) * 16'666'667LL);
        }
        QVERIFY(!hold.waitsForBase(8300 * MS));
        // Never held longer than this, from when it came.
        QCOMPARE(VideoHold::kBaseWaitNs, S);
    }

    void the90kTimestampUnwraps()
    {
        VideoHold hold(m_Together.get(), fakeClock());
        qint64 before = hold.arrived(0xFFFFFF00u, 1, S);
        qint64 after = hold.arrived(0x100u, 2, S + 16 * MS);
        QCOMPARE(after - before, MediaSchedule::videoNs(0x200));
        // A decoded frame's 32-bit stamp is placed nearest the last arrival.
        QCOMPARE(hold.rtpNsNear(0xFFFFFF80u), before + MediaSchedule::videoNs(0x80));
        QCOMPARE(hold.rtpNsNear(0x100u), after);
    }

    void theLeadIsAHundredMs()
    {
        QCOMPARE(VideoHold::releaseAtNs(5 * S), 5 * S - 100 * MS);
    }

    // --- PresentedTime ---

    void aTimeOnAnotherClockIsMovedToThisOne()
    {
        // moonlight-common-c's LiGetMicroseconds (CLOCK_MONOTONIC_RAW from its
        // start): a packet received 1.5 ms before that clock's now, on ours.
        qint64 rx = 1'000 * 1000LL;
        qint64 liNow = 2'500 * 1000LL;
        QCOMPARE(PresentedTime::onThisClock(rx, liNow, 7 * S), 7 * S - 1500 * 1000LL);
        // A clock behind ours or ahead of it alike.
        QCOMPARE(PresentedTime::onThisClock(9 * S, 10 * S, 3 * S), 2 * S);
    }

    // The host's own sound (HostSound)

    void theHostsSoundPlaysAtCapturePlusD()
    {
        useHostSound();
        answer(answerFor(300, 300, 0));
        *m_HostPlaying = true;
        m_HostFrom = 0;
        // The stretch's end leaves a few ms, trimmed out over some 15 s.
        runUntil(kEased + 26 * S);
        QVERIFY(m_Scheduler->onHostSound());
        QVERIFY(m_Scheduler->playingAtD());
        // No Moonlight base needed: timed by capture, trimmed, never nudged.
        // (Within the deadband: the trim's PI still swings a few tenths of a ms.)
        auto [worst, count] = worstHostOff(*m_Sink, kEased + 22 * S, 300);
        QVERIFY(count > 100'000);
        QVERIFY2(worst < kRestNs, qPrintable(QString("%1 us off D").arg(worst / 1e3)));
        QCOMPARE(m_Scheduler->nudges(), 0);
        QCOMPARE(m_Scheduler->pastDue(), 0);
        // Told back: D less what follows the take (the sink's 20 ms and
        // packet beyond aheadMs), so the receiver conceals by when it is needed.
        NEAR(m_Host->delayNs(), 275 * MS, 2 * MS);
        // Moonlight's sound is not queued meanwhile.
        auto [moonWorst, moonCount] = worstOff(*m_Sink, kEased + 2 * S, 300);
        Q_UNUSED(moonWorst);
        QCOMPARE(moonCount, 0);
    }

    // --- The host's instant/synced switches (Android 0.9.5-rc6) ---

    void atDASwitchToInstantCutsAtTheMark()
    {
        useHostSound();
        answer(answerFor(300, 300, 0));
        *m_HostPlaying = true;
        m_HostFrom = 0;
        runUntil(kEased + 4 * S);
        QVERIFY(m_Scheduler->playingAtD());
        const qint64 mark = kEased + 5 * S + H;
        QVERIFY(m_Together->setModeFromStream(ModeSwitch{false, mark, false}, ModeSwitch{true, 0, false}));
        runUntil(kEased + 8 * S);
        QVERIFY(m_Scheduler->onHostSound());
        QVERIFY(!m_Scheduler->playingAtD());
        QCOMPARE(m_Host->delayNs(), 0LL);
        // Cut when the mark's block comes, not D after it: what was due at D before the mark is
        // let go, and from the mark it is heard as soon as it can. What the sink already held
        // (aheadMs 60, a packet, its 20 ms) and the 20 ms fade are heard out first.
        const qint64 cut = mark - H + kFastest;
        const qint64 heardOut = cut + 120 * MS;
        QVERIFY(heardBefore(mark, cut, heardOut) > 0);
        QCOMPARE(heardBefore(mark, heardOut, kEased + 8 * S), 0);
        auto [worst, count] = worstHostOff(*m_Sink, heardOut, 0);
        QVERIFY(count > 50'000);
        QVERIFY2(worst < 100 * MS, qPrintable(QString("heard %1 ms after capture").arg(worst / 1e6)));
        // At D right up to the cut (the few ms the ease's end leaves still being trimmed out).
        auto [atD, atDCount] = worstHostOff(*m_Sink, kEased + 4 * S, 300, cut);
        QVERIFY(atDCount > 30'000);
        QVERIFY2(atD < 5 * MS, qPrintable(QString("%1 ms off D").arg(atD / 1e6)));
        QCOMPARE(m_Scheduler->pastDue(), 0);
    }

    void instantPlaysAsSoonAsItCanUnderAGroupAtD()
    {
        useHostSound();
        answer(answerFor(300, 300, 0));
        QVERIFY(m_Together->setModeFromStream(ModeSwitch{false, 0, false}, std::nullopt));
        *m_HostPlaying = true;
        m_HostFrom = 0;
        runUntil(4 * S);
        QVERIFY(m_Scheduler->onHostSound());
        QVERIFY(!m_Scheduler->playingAtD());
        QCOMPARE(m_Host->delayNs(), 0LL);
        auto [worst, count] = worstHostOff(*m_Sink, 2 * S, 0);
        QVERIFY(count > 50'000);
        QVERIFY2(worst < 100 * MS, qPrintable(QString("heard %1 ms after capture").arg(worst / 1e6)));
    }

    void modesAreTheHostsSoundsOnly()
    {
        // Moonlight's own sound is not the host's to switch: it stays at D, the host's blocks
        // coming (not playing) and instant from the start.
        useHostSound();
        answer(answerFor(300, 300, 0));
        QVERIFY(m_Together->setModeFromStream(ModeSwitch{false, 0, false}, std::nullopt));
        m_HostFrom = 0;
        runUntil(kEased + 2 * S);
        QVERIFY(!m_Scheduler->onHostSound());
        QVERIFY(m_Scheduler->playingAtD());
    }

    void aSwitchToSyncedThatSaysJumpGoesOntoDAtOnce()
    {
        switchBackToSynced(true);
        // The mark's block is due at its capture plus D: on the line from there, no ease.
        const qint64 due = 5 * S + 300 * MS;
        auto [worst, count] = worstHostOff(*m_Sink, due + 50 * MS, 300);
        QVERIFY(count > 150'000);
        QVERIFY2(worst < 3 * MS, qPrintable(QString("%1 ms off D").arg(worst / 1e6)));
        QCOMPARE(m_Scheduler->pastDue(), 0);
    }

    void aSwitchToSyncedThatSaysEaseEasesOntoD()
    {
        switchBackToSynced(false);
        // From where it was heard instant, at the glide rate: a second on it is still far off D.
        auto [worst, count] = worstHostOff(*m_Sink, 6 * S, 300, 7 * S);
        QVERIFY(count > 30'000);
        QVERIFY2(worst > 100 * MS, qPrintable(QString("%1 ms off D").arg(worst / 1e6)));
    }

    void aDriftingSinkIsTrimmedNotNudged()
    {
        useHostSound();
        m_Sink->setDriftPpm(120);
        answer(answerFor(300, 300, 0));
        *m_HostPlaying = true;
        m_HostFrom = 0;
        runUntil(80 * S);
        // In step the host's sound is resampled by a few ppm: no frame is
        // left out or played twice. The trim's PI (100 ppm/ms, 5 ppm/ms*s,
        // Android's) takes the error down slowly: about 1 ms 20 s in, a
        // quarter of that a minute later.
        QCOMPARE(m_Scheduler->nudges(), 0);
        auto [early, earlyCount] = worstHostOff(*m_Sink, 20 * S, 300, 30 * S);
        auto [worst, count] = worstHostOff(*m_Sink, 70 * S, 300);
        QVERIFY(earlyCount > 300'000);
        QVERIFY(count > 300'000);
        QVERIFY2(worst < early / 2, qPrintable(QString("%1 us, then %2 us off D").arg(early / 1e3).arg(worst / 1e3)));
        QVERIFY2(worst < 300'000, qPrintable(QString("%1 us off D").arg(worst / 1e3)));
    }

    void asSoonAsItCanTheHostsDelayIsNone()
    {
        useHostSound();
        answer(answerFor(0, 0, 0));
        *m_HostPlaying = true;
        m_HostFrom = 0;
        runUntil(4 * S);
        QVERIFY(m_Scheduler->onHostSound());
        QVERIFY(!m_Scheduler->playingAtD());
        QCOMPARE(m_Host->delayNs(), 0LL);
        auto [worst, count] = worstHostOff(*m_Sink, 2 * S, 0);
        QVERIFY(count > 50'000);
        QVERIFY2(worst < 100 * MS, qPrintable(QString("heard %1 ms after capture").arg(worst / 1e6)));
    }

    void switchingSourcesCrossfadesBothWays()
    {
        useHostSound();
        answer(answerFor(300, 300, 0));
        m_HostFrom = 0;
        runUntil(kEased + 4 * S);
        QVERIFY(!m_Scheduler->onHostSound());
        *m_HostPlaying = true;
        runUntil(kEased + 7 * S);
        QVERIFY(m_Scheduler->onHostSound());
        *m_HostPlaying = false;
        runUntil(kEased + 10 * S);
        QVERIFY(!m_Scheduler->onHostSound());
        // Moonlight's frames are heard as their numbers (up to ~500 000 here),
        // the host's under 1: a switch with no crossfade is a step of the
        // whole level; faded over 20 ms (960 frames), it is a thousandth.
        const float step = largestStep(*m_Sink, kEased + 3500 * MS, kEased + 10 * S);
        QVERIFY2(step < 1000, qPrintable(QString("a step of %1").arg(step)));
        // Each source plays at D on its own side of the switch.
        // (Until the switch back, whose fade-in starts under 1 too.)
        auto [hostWorst, hostCount] = worstHostOff(*m_Sink, kEased + 5500 * MS, 300, kEased + 7 * S);
        QVERIFY(hostCount > 50'000);
        QVERIFY2(hostWorst < MS, qPrintable(QString("%1 ms off D").arg(hostWorst / 1e6)));
    }

    void moonlightsBaseIsKeptWhileTheHostsSoundPlays()
    {
        useHostSound();
        answer(answerFor(300, 300, 0));
        m_HostFrom = 0;
        *m_HostPlaying = true;
        runUntil(kEased + 6 * S);
        *m_HostPlaying = false;
        runUntil(kEased + 10 * S);
        // Back on Moonlight's sound, at D at once, from the base kept meanwhile.
        auto [worst, count] = worstOff(*m_Sink, kEased + 7 * S, 300);
        QVERIFY(count > 100'000);
        QVERIFY2(worst < MS, qPrintable(QString("%1 ms off D").arg(worst / 1e6)));
    }

    void aHostBlockHeardWhollyLateIsDropped()
    {
        useHostSound();
        answer(answerFor(300, 300, 0));
        *m_HostPlaying = true;
        m_HostFrom = 0;
        // Half a second of blocks comes at once, the first 200 ms of them past due.
        m_StallFrom = kEased + 5 * S;
        m_StallTo = kEased + 5500 * MS;
        runUntil(kEased + 10 * S);
        QVERIFY(m_Scheduler->pastDue() > 0);
        // And no backlog: back at D straight after.
        auto [worst, count] = worstHostOff(*m_Sink, kEased + 7 * S, 300);
        QVERIFY(count > 100'000);
        QVERIFY2(worst < kRestNs, qPrintable(QString("%1 us off D").arg(worst / 1e3)));
    }

    void aStepInTheHostsCaptureTimeIsTakenOutAtOnce()
    {
        useHostSound();
        answer(answerFor(300, 300, 0));
        *m_HostPlaying = true;
        m_HostFrom = 0;
        runUntil(kEased + 5 * S);
        const int jumps = m_Scheduler->jumps();
        // The host re-anchored its timeline 8 ms on: under jumpMs, but a
        // step, so waited out at once rather than trimmed for seconds.
        m_ShiftFrom = m_NextBlock + 10;
        m_ShiftNs = 8 * MS;
        runUntil(kEased + 7 * S);
        QVERIFY(m_Scheduler->jumps() > jumps);
        auto [worst, count] = worstHostOff(*m_Sink, kEased + 5600 * MS, 300);
        QVERIFY(count > 50'000);
        QVERIFY2(worst < kRestNs, qPrintable(QString("%1 us off D").arg(worst / 1e3)));
    }

    void aJoinerWaitsWhileTheHostsSoundStarts()
    {
        useHostSound();
        answer(answerFor(300, 300, 0));
        // Subscribed, no block yet: Moonlight's sound at D does not decide the join.
        *m_HostStarting = true;
        runUntil(10 * S);
        QVERIFY(!m_Sink->mutes().empty());
        QCOMPARE(m_Sink->mutes().back(), true);
        // The host's sound fell back: decided on Moonlight's.
        *m_HostStarting = false;
        runUntil(16 * S);
        QCOMPARE(m_Sink->mutes().back(), false);
    }

    void presentedTimeFollowsTheGraphDelay()
    {
        // 1024 ticks of a 48 kHz graph to the device, 240 frames queued, 16 in the converter.
        QCOMPARE(PresentedTime::pipeWireAheadNs(1024, 1, 48000, 16, 240, 48000),
                 1024 * S / 48000 + (16 + 240) * S / 48000);
        // The graph at 44.1 kHz, the stream at 48 kHz: each in its own rate.
        QCOMPARE(PresentedTime::pipeWireAheadNs(441, 1, 44100, 0, 480, 48000), 10 * MS + 10 * MS);
        // No rate yet: nothing from the graph.
        QCOMPARE(PresentedTime::pipeWireAheadNs(1024, 0, 0, 0, 0, 48000), 0LL);
    }
};

int runAudioSchedulerTests(int argc, char** argv)
{
    AudioSchedulerTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_audioscheduler.moc"
