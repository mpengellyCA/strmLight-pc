// StrmQt fork: playing together end to end on this computer, headless: the
// fake StrmQt host's plan (D = 300 ms), a SyncSession, the synced audio
// renderer on the private PipeWire, and the video queue, fed in real time by
// a stand-in for moonlight-common-c.
#include "fakelimelight.h"
#include "fakestrmqt.h"
#include "privatepipewire.h"
#include "testcert.h"

#include "audioscheduler.h"
#include "certpin.h"
#include "monotonic.h"
#include "playtogether.h"
#include "syncedaudio.h"
#include "syncsession.h"
#include "syncvideo.h"

#include <QElapsedTimer>
#include <QTest>

#include <atomic>
#include <cmath>
#include <limits>
#include <map>
#include <mutex>
#include <thread>

using namespace StrmQt;

namespace {

constexpr qint64 MS = 1'000'000LL;
constexpr int RATE = 48000;
constexpr int CH = 2;
constexpr int PACKET = 240; // 5 ms
constexpr int D_MS = 300;

QByteArray answerAt(int delayMs)
{
    return QString("{\"delayMs\":%1,\"tvs\":2,\"synced\":true,\"playing\":true,"
                   "\"move\":{\"fromMs\":%1,\"toMs\":%1,\"atHostNs\":\"0\",\"ratePct\":3.0}}")
            .arg(delayMs).toUtf8();
}

// The stream's sound, a packet every 5 ms in real time, through the renderer
// as Moonlight's decoder thread would; and its picture, a frame every 1/60 s.
class Stream
{
public:
    explicit Stream(bool video, bool frameTimes = true) : m_Video(video), m_FrameTimes(frameTimes) {}
    ~Stream() { stop(); }

    void start(SyncedAudioRenderer* renderer)
    {
        m_Renderer = renderer;
        m_Quit = false;
        m_Thread = std::thread([this]() { run(); });
    }
    void setRenderer(SyncedAudioRenderer* renderer)
    {
        std::lock_guard<std::mutex> lock(m_Lock);
        m_Renderer = renderer;
        m_Failed = false;
    }
    void stop()
    {
        m_Quit = true;
        if (m_Thread.joinable()) {
            m_Thread.join();
        }
    }
    bool failed() const { return m_Failed.load(); }
    qint64 arrivedNs(uint32_t rtp)
    {
        std::lock_guard<std::mutex> lock(m_Lock);
        auto it = m_FrameArrived.find(rtp);
        return it == m_FrameArrived.end() ? 0 : it->second;
    }

private:
    void run()
    {
        qint64 start = nowNs();
        qint64 packet = 0;
        int frame = 0;
        while (!m_Quit) {
            qint64 nextPacket = start + packet * 5 * MS;
            qint64 nextFrame = start + qint64(frame) * 1'000'000'000LL / 60;
            qint64 next = m_Video ? std::min(nextPacket, nextFrame) : nextPacket;
            qint64 wait = next - nowNs();
            if (wait > 0) {
                std::this_thread::sleep_for(std::chrono::nanoseconds(wait));
            }
            if (m_Video && nextFrame <= nextPacket) {
                uint32_t rtp = uint32_t(frame * 1500);
                {
                    std::lock_guard<std::mutex> lock(m_Lock);
                    m_FrameArrived[rtp] = nowNs();
                }
                FakeLimelight::pushFrame(rtp, frame + 1, frame % 120 == 0 ? FRAME_TYPE_IDR : FRAME_TYPE_PFRAME,
                                         m_FrameTimes ? LiGetMicroseconds() : 0, QByteArray(64, char(frame)));
                frame++;
                continue;
            }
            std::lock_guard<std::mutex> lock(m_Lock);
            if (m_Renderer && !m_Failed) {
                FakeLimelight::setAudioSample(uint32_t(packet * 5), LiGetMicroseconds());
                int size = PACKET * CH * int(sizeof(float));
                auto* pcm = static_cast<float*>(m_Renderer->getAudioBuffer(&size));
                for (int i = 0; i < PACKET; i++) {
                    float v = 0.1f * std::sin(float(packet * PACKET + i) * 0.05f);
                    pcm[i * CH] = pcm[i * CH + 1] = v;
                }
                if (!m_Renderer->submitAudio(size)) {
                    m_Failed = true;
                }
            }
            packet++;
        }
    }

    bool m_Video;
    bool m_FrameTimes;
    std::thread m_Thread;
    std::atomic<bool> m_Quit{false};
    std::atomic<bool> m_Failed{false};
    std::mutex m_Lock;
    SyncedAudioRenderer* m_Renderer = nullptr;
    std::map<uint32_t, qint64> m_FrameArrived;
};

// A frame from the queue within ms (QTRY would poll once more after).
bool pollFor(SyncVideoQueue& queue, PDECODE_UNIT* du, int ms)
{
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < ms) {
        if (queue.poll(du)) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return false;
}

// Moonlight's decoder thread, as ffmpeg.cpp uses the queue: each frame
// taken, "decoded", held until due; when each was shown.
class Decoder
{
public:
    explicit Decoder(std::shared_ptr<SyncVideoQueue> queue) : m_Queue(std::move(queue))
    {
        SDL_AtomicSet(&m_Quit, 0);
        m_Thread = std::thread([this]() { run(); });
    }
    ~Decoder() { stop(); }
    void stop()
    {
        SDL_AtomicSet(&m_Quit, 1);
        if (m_Thread.joinable()) {
            m_Thread.join();
        }
    }
    std::vector<std::pair<uint32_t, qint64>> shown()
    {
        std::lock_guard<std::mutex> lock(m_Lock);
        return m_Shown;
    }
    // When each frame was handed to the decoder.
    std::vector<std::pair<uint32_t, qint64>> taken()
    {
        std::lock_guard<std::mutex> lock(m_Lock);
        return m_Taken;
    }

private:
    void run()
    {
        while (!SDL_AtomicGet(&m_Quit)) {
            PDECODE_UNIT du;
            if (!m_Queue->wait(&du)) {
                continue;
            }
            uint32_t rtp = du->rtpTimestamp;
            {
                std::lock_guard<std::mutex> lock(m_Lock);
                m_Taken.emplace_back(rtp, nowNs());
            }
            m_Queue->complete(DR_OK);
            m_Queue->waitToShow(int64_t(rtp), &m_Quit);
            std::lock_guard<std::mutex> lock(m_Lock);
            m_Shown.emplace_back(rtp, nowNs());
        }
    }

    std::shared_ptr<SyncVideoQueue> m_Queue;
    SDL_atomic_t m_Quit;
    std::thread m_Thread;
    std::mutex m_Lock;
    std::vector<std::pair<uint32_t, qint64>> m_Shown;
    std::vector<std::pair<uint32_t, qint64>> m_Taken;
};

}

class PlayTogetherIntegrationTest : public QObject
{
    Q_OBJECT

    TestIdentity m_Identity;
    std::unique_ptr<FakeStrmQt> m_Server;
    std::unique_ptr<PrivatePipeWire> m_PipeWire;
    std::shared_ptr<PlayTogether> m_Together;
    std::shared_ptr<SyncSession> m_Session;

    std::unique_ptr<SyncedAudioRenderer> renderer()
    {
        auto r = std::make_unique<SyncedAudioRenderer>(m_Session);
        OPUS_MULTISTREAM_CONFIGURATION config;
        memset(&config, 0, sizeof(config));
        config.sampleRate = RATE;
        config.channelCount = CH;
        config.samplesPerFrame = PACKET;
        if (!r->prepareForPlayback(&config) || !m_PipeWire->link("StrmLight")) {
            return nullptr;
        }
        return r;
    }

    std::shared_ptr<AudioScheduler> scheduler() { return m_Session->audioFor(RATE, CH, PACKET); }

private slots:
    void initTestCase() { m_Identity = TestIdentity::make("StrmQt"); }

    void init()
    {
        FakeLimelight::reset();
        m_Server = std::make_unique<FakeStrmQt>(m_Identity);
        QString token = m_Server->pairDevice();
        QString fingerprint = CertPin::fetch("127.0.0.1", m_Server->port(), 2000);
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
        m_Session->start();
        QVERIFY(m_Together->tick());
    }

    void cleanup()
    {
        SyncVideoQueue::stopForActiveSession();
        if (m_Session) {
            m_Session->stop();
        }
        m_Session.reset();
        m_Together.reset();
        m_Server.reset();
        m_PipeWire.reset();
    }

    void soundAndPictureBothPlayAtD()
    {
        if (!PrivatePipeWire::isolated()) {
            QSKIP("no private PipeWire");
        }
        m_PipeWire = std::make_unique<PrivatePipeWire>();
        QString why;
        QVERIFY2(m_PipeWire->start(&why), qPrintable(why));
        std::shared_ptr<SyncVideoQueue> queue = SyncVideoQueue::forActiveSession();
        QVERIFY(queue);
        Decoder decoder(queue);
        auto audio = renderer();
        QVERIFY(audio);
        Stream stream(true);
        stream.start(audio.get());

        QTRY_VERIFY_WITH_TIMEOUT(scheduler()->playingAtD(), 6000);
        // Onto D as a player comes to it (Android 0.9.5-rc4): the sound eases
        // from where it was first heard, some 7 s; the picture glides at 1.5x
        // that pace and is there before it. Looked at from then on.
        QTRY_VERIFY_WITH_TIMEOUT(m_Together->plan() && !m_Together->plan()->ease, 15000);
        QTest::qWait(500);
        qint64 atD = nowNs();
        QTest::qWait(3000);
        qint64 settledAt = atD;
        QVERIFY2(std::abs(scheduler()->smoothedErrorMs()) < 5,
                 qPrintable(QString("sound %1 ms off D").arg(scheduler()->smoothedErrorMs())));
        // The writer sleeps between packets at D: not a spinning core.
        int turns = scheduler()->writerTurns();
        QTest::qWait(1000);
        int perSecond = scheduler()->writerTurns() - turns;
        QVERIFY2(perSecond < 2000, qPrintable(QString("%1 writer turns a second").arg(perSecond)));
        QVERIFY(!stream.failed());

        stream.stop();
        decoder.stop();
        // Each picture shown D after it arrived (its capture, give or take
        // the delivery), once the sound was at D.
        int counted = 0;
        qint64 worst = 0;
        for (auto [rtp, shownAt] : decoder.shown()) {
            qint64 arrived = stream.arrivedNs(rtp);
            if (arrived < settledAt) {
                continue;
            }
            qint64 off = (shownAt - arrived) - D_MS * MS;
            worst = std::max(worst, std::abs(off));
            counted++;
        }
        QVERIFY2(counted > 50, qPrintable(QString::number(counted)));
        // From when the sound is at D, no frame goes to the decoder sooner
        // than the lead before it is due (the decoder is idle at first), and
        // none is shown ahead of the sound.
        qint64 soonest = std::numeric_limits<qint64>::max();
        for (auto [rtp, takenAt] : decoder.taken()) {
            qint64 arrived = stream.arrivedNs(rtp);
            if (arrived >= atD) {
                soonest = std::min(soonest, takenAt - arrived);
            }
        }
        qint64 lead = VideoHold::kLeadNs;
        QVERIFY2(soonest > D_MS * MS - lead - 30 * MS,
                 qPrintable(QString("a frame went to the decoder %1 ms after it arrived").arg(soonest / 1e6)));
        for (auto [rtp, shownAt] : decoder.shown()) {
            qint64 arrived = stream.arrivedNs(rtp);
            if (arrived >= atD) {
                QVERIFY2(shownAt - arrived > D_MS * MS - 30 * MS,
                         qPrintable(QString("frame %1 shown %2 ms after it arrived").arg(rtp / 1500).arg((shownAt - arrived) / 1e6)));
            }
        }
        QVERIFY2(worst < 30 * MS, qPrintable(QString("a picture %1 ms off D").arg(worst / 1e6)));
    }

    // Android 0.9.5-rc4's ways onto and off D, on a real sink: an ease onto
    // it, a glide down when dropped to solo, an ease back onto the group when
    // switched back on mid glide; never a jump (no frames skipped or
    // waited out) after its first packet at D.
    void aPcEasesOntoDGlidesDownSoloAndEasesBackMidGlide()
    {
        if (!PrivatePipeWire::isolated()) {
            QSKIP("no private PipeWire");
        }
        m_PipeWire = std::make_unique<PrivatePipeWire>();
        QString why;
        QVERIFY2(m_PipeWire->start(&why), qPrintable(why));
        auto audio = renderer();
        QVERIFY(audio);
        std::shared_ptr<AudioScheduler> writer = scheduler();
        Stream stream(false);
        stream.start(audio.get());

        QTRY_VERIFY_WITH_TIMEOUT(writer->playingAtD(), 6000);
        QTRY_VERIFY_WITH_TIMEOUT(m_Together->plan() && m_Together->plan()->ease, 2000);
        const int jumps = writer->jumps();
        QVERIFY2(m_Together->plan()->ease->fromMs() < 0, qPrintable(QString::number(m_Together->plan()->ease->fromMs())));
        QTRY_VERIFY_WITH_TIMEOUT(!m_Together->plan()->ease, 15000);
        QCOMPARE(writer->jumps(), jumps);

        // Dropped to solo: its own glide down from where it is heard.
        m_Server->setSyncAnswer("{\"delayMs\":0,\"tvs\":2,\"synced\":false,\"playing\":true}");
        QVERIFY(m_Together->tick());
        QTRY_VERIFY_WITH_TIMEOUT(m_Together->plan() && m_Together->plan()->move.toMs() == 0, 2000);
        std::shared_ptr<const GlidePlan> down = m_Together->plan();
        QVERIFY(down->scheduled && !down->prev);
        QVERIFY2(std::abs(down->move.fromMs() - D_MS) <= 5, qPrintable(QString::number(down->move.fromMs())));
        QTest::qWait(2000);
        QVERIFY(writer->playingAtD());
        QCOMPARE(writer->jumps(), jumps);

        // Switched back on some 60 ms down: eased back onto the group's line.
        m_Server->setSyncAnswer(answerAt(D_MS));
        QVERIFY(m_Together->tick());
        QTRY_VERIFY_WITH_TIMEOUT(m_Together->plan() && m_Together->plan()->move.toMs() == D_MS
                                         && m_Together->plan()->ease, 2000);
        const int off = m_Together->plan()->ease->fromMs();
        QVERIFY2(off < -20 && off > -150, qPrintable(QString::number(off)));
        QTest::qWait(1500);
        QCOMPARE(writer->jumps(), jumps);
        QVERIFY(!stream.failed());
        stream.stop();
    }

    void framesWithNoArrivalTimeAreHeldAtMostASecond()
    {
        if (!PrivatePipeWire::isolated()) {
            QSKIP("no private PipeWire");
        }
        m_PipeWire = std::make_unique<PrivatePipeWire>();
        QString why;
        QVERIFY2(m_PipeWire->start(&why), qPrintable(why));
        std::shared_ptr<SyncVideoQueue> queue = SyncVideoQueue::forActiveSession();
        Decoder decoder(queue);
        auto audio = renderer();
        QVERIFY(audio);
        // The picture's frames say no arrival time: its base is never known.
        Stream stream(true, false);
        stream.start(audio.get());
        QTRY_VERIFY_WITH_TIMEOUT(scheduler()->playingAtD(), 6000);
        qint64 atD = nowNs();
        QTest::qWait(2500);
        stream.stop();
        decoder.stop();
        int late = 0;
        for (auto [rtp, shownAt] : decoder.shown()) {
            qint64 arrived = stream.arrivedNs(rtp);
            if (arrived >= atD) {
                QVERIFY2(shownAt - arrived < 1100 * MS,
                         qPrintable(QString("frame %1 held %2 ms").arg(rtp / 1500).arg((shownAt - arrived) / 1e6)));
                late++;
            }
        }
        // Still shown, not frozen.
        QVERIFY2(late > 50, qPrintable(QString::number(late)));
        // And once the second is up, at once: not a second behind for good.
        int after = 0;
        for (auto [rtp, shownAt] : decoder.shown()) {
            qint64 arrived = stream.arrivedNs(rtp);
            if (arrived >= atD + 1500 * MS) {
                QVERIFY2(shownAt - arrived < 50 * MS,
                         qPrintable(QString("frame %1 held %2 ms").arg(rtp / 1500).arg((shownAt - arrived) / 1e6)));
                after++;
            }
        }
        QVERIFY(after > 30);
    }

    void withNoPlanThePictureGoesAtOnce()
    {
        // No sound at D (no renderer): nothing is held.
        std::shared_ptr<SyncVideoQueue> queue = SyncVideoQueue::forActiveSession();
        Decoder decoder(queue);
        Stream stream(true);
        stream.start(nullptr);
        QTest::qWait(1000);
        stream.stop();
        decoder.stop();
        auto shown = decoder.shown();
        QVERIFY(shown.size() > 40);
        for (auto [rtp, shownAt] : shown) {
            qint64 late = shownAt - stream.arrivedNs(rtp);
            QVERIFY2(late < 30 * MS, qPrintable(QString("held %1 ms").arg(late / 1e6)));
        }
    }

    void whenPipeWireGoesAwayTheRendererIsRebuiltAndPlaysOnAtD()
    {
        if (!PrivatePipeWire::isolated()) {
            QSKIP("no private PipeWire");
        }
        m_PipeWire = std::make_unique<PrivatePipeWire>();
        QString why;
        QVERIFY2(m_PipeWire->start(&why), qPrintable(why));
        auto audio = renderer();
        QVERIFY(audio);
        std::shared_ptr<AudioScheduler> writer = scheduler();
        Stream stream(false);
        stream.start(audio.get());
        QTRY_VERIFY_WITH_TIMEOUT(writer->playingAtD(), 6000);

        m_PipeWire->stop();
        // Moonlight makes the renderer again when submitAudio says so.
        QTRY_VERIFY_WITH_TIMEOUT(stream.failed(), 2000);
        QVERIFY2(m_PipeWire->start(&why), qPrintable(why));
        stream.setRenderer(nullptr);
        audio = renderer();
        QVERIFY(audio);
        stream.setRenderer(audio.get());
        // The same writer, at D again soon.
        QCOMPARE(scheduler(), writer);
        QTest::qWait(500);
        QTRY_VERIFY_WITH_TIMEOUT(writer->playingAtD(), 4000);
        QTRY_VERIFY_WITH_TIMEOUT(std::abs(writer->smoothedErrorMs()) < 5, 4000);
        QVERIFY(!stream.failed());
        stream.stop();
    }

    void afterAFrameThatCannotBeDecodedOnlyAnIdrFrameComesOut()
    {
        std::shared_ptr<SyncVideoQueue> queue = SyncVideoQueue::forActiveSession();
        FakeLimelight::pushFrame(0, 1, FRAME_TYPE_IDR, LiGetMicroseconds(), "i");
        PDECODE_UNIT du;
        QVERIFY(pollFor(*queue, &du, 1000));
        QCOMPARE(du->frameNumber, 1);
        for (int n = 2; n <= 4; n++) {
            FakeLimelight::pushFrame(uint32_t(n * 1500), n, FRAME_TYPE_PFRAME, LiGetMicroseconds(), "p");
        }
        QTRY_COMPARE_WITH_TIMEOUT(FakeLimelight::framesWaiting(), 0, 1000);
        queue->complete(DR_NEED_IDR);
        QCOMPARE(FakeLimelight::idrRequests(), 1);
        // What was held is let go, and P frames until the IDR frame.
        QVERIFY(!queue->poll(&du));
        FakeLimelight::pushFrame(5 * 1500, 5, FRAME_TYPE_PFRAME, LiGetMicroseconds(), "p");
        FakeLimelight::pushFrame(6 * 1500, 6, FRAME_TYPE_IDR, LiGetMicroseconds(), "i");
        QVERIFY(pollFor(*queue, &du, 1000));
        QCOMPARE(du->frameNumber, 6);
        QCOMPARE(QByteArray(du->bufferList->data, du->bufferList->length), QByteArray("i"));
        queue->complete(DR_OK);
        QCOMPARE(FakeLimelight::idrRequests(), 1);
    }

    void stoppingTheSessionsQueueWakesItsWaitingThread()
    {
        std::shared_ptr<SyncVideoQueue> queue = SyncVideoQueue::forActiveSession();
        QTest::qWait(100); // its thread waits in LiWaitForNextVideoFrame
        QElapsedTimer t;
        t.start();
        SyncVideoQueue::stopForActiveSession();
        QVERIFY(t.elapsed() < 500);
        PDECODE_UNIT du;
        QVERIFY(!queue->wait(&du));
        // The next session's ask makes a new one.
        QVERIFY(SyncVideoQueue::forActiveSession() != queue);
    }
};

int runPlayTogetherIntegrationTests(int argc, char** argv)
{
    PlayTogetherIntegrationTest t;
    return QTest::qExec(&t, argc, argv);
}

#include "tst_playtogether_integration.moc"
