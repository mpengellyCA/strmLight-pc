#include "certpin.h"
#include "fakeaudiohost.h"
#include "fakestrmqt.h"
#include "hostsound.h"
#include "strmqtaudio.h"
#include "testcert.h"
#include "testutil.h"

#include <QTest>

#include <atomic>
#include <memory>

using namespace StrmQt;
using namespace StrmQt::audio;

// HostSound, the host's sound between the receiver and the audio writer.
// Ported from Android's StrmQtSourceTest (58811a9d) where the PC has the
// same thing to do: it has no 16-bit track (the sink is float) and no
// refused track to ask again for (it asks for stereo 48 kHz only).

namespace {

constexpr qint64 kMs = 1'000'000;

}

class HostSoundTest : public QObject
{
    Q_OBJECT

    std::shared_ptr<std::atomic<qint64>> m_Local;
    std::unique_ptr<HostSound> m_Sound;

private slots:
    void init()
    {
        m_Local = std::make_shared<std::atomic<qint64>>(1000 * kMs);
        m_Sound = std::make_unique<HostSound>([l = m_Local] { return l->load(); }, 60);
    }

    void theHostsBlocksBecomeTheWritersPackets()
    {
        int32_t pcm[] = {1 << 16, -(1 << 16), 0x12345678, 0};
        // Not taken before the writer is.
        m_Sound->block(5, pcm, 2, 48000, 2, 16, 9);
        QCOMPARE(m_Sound->size(), 0);
        m_Sound->setAccepting(true);
        m_Sound->block(5, pcm, 2, 48000, 2, 16, 9);
        std::unique_ptr<HostSound::Block> b = m_Sound->poll();
        QVERIFY(b);
        QCOMPARE(b->captureNs, 5LL);
        QCOMPARE(b->rate, 48000);
        QCOMPARE(b->channels, 2);
        QCOMPARE(b->frames(), 2);
        QCOMPARE(b->pcm[0], 1.0f / 32768);
        QCOMPARE(b->pcm[1], -1.0f / 32768);
        QCOMPARE(b->pcm[2], float(0x12345678 / 2147483648.0));
        QCOMPARE(b->pcm[3], 0.0f);
        // 24-bit at 96 kHz the same way; a copy, not the receiver's buffer.
        int32_t deep[] = {1 << 16, 0, 0x12345678, 0};
        m_Sound->block(6, deep, 2, 96000, 2, 24, 9);
        deep[0] = 0;
        b = m_Sound->poll();
        QCOMPARE(b->rate, 96000);
        QCOMPARE(b->pcm[0], 1.0f / 32768);
        QCOMPARE(b->pcm[2], float(0x12345678 / 2147483648.0));
        m_Sound->lost(7, 480);
        QCOMPARE(m_Sound->lostBlocks(), 1);
    }

    void notTakingClearsTheQueueAndTheDelay()
    {
        m_Sound->setAccepting(true);
        int32_t pcm[] = {0, 0};
        m_Sound->block(5, pcm, 1, 48000, 2, 16, 9);
        m_Sound->setDelayNs(300 * kMs);
        QCOMPARE(m_Sound->delayNs(), 300 * kMs);
        m_Sound->setDelayNs(-5);
        QCOMPARE(m_Sound->delayNs(), 0LL);
        m_Sound->setDelayNs(300 * kMs);
        m_Sound->setAccepting(false);
        QCOMPARE(m_Sound->size(), 0);
        QCOMPARE(m_Sound->delayNs(), 0LL);
    }

    void onlyBlocksThatArrivedAreCountedAsLate()
    {
        m_Sound->setAccepting(true);
        std::vector<int32_t> pcm(960);
        for (int k = 0; k < CaptureLateness::kMinSamples - 1; k++) {
            m_Sound->block(k * 10 * kMs, pcm.data(), 480, 48000, 2, 16, k * 10 * kMs + 4 * kMs);
        }
        // A concealment has no arrival.
        m_Sound->block(0, pcm.data(), 480, 48000, 2, 16, StrmQtAudio::kNoTime);
        QVERIFY(!m_Sound->lateKnown());
        m_Sound->block(0, pcm.data(), 480, 48000, 2, 16, 4 * kMs);
        QVERIFY(m_Sound->lateKnown());
        QCOMPARE(m_Sound->latePercentilesNs(m_Local->load(), {0.5})[0], 4 * kMs);
    }

    void aStepInCaptureTimeIsAResync()
    {
        // Nothing before: no step.
        QVERIFY(!m_Sound->step(1000 * kMs, 480, 48000));
        QVERIFY(!m_Sound->step(1010 * kMs, 480, 48000));
        // Within a millisecond of following on: drift, not a step.
        QVERIFY(!m_Sound->step(1020 * kMs + 999'999, 480, 48000));
        QVERIFY(m_Sound->step(1040 * kMs, 480, 48000));
        m_Sound->forgetPrevious();
        QVERIFY(!m_Sound->step(5000 * kMs, 480, 48000));
    }

    void asSoonAsItCanWhatWaitsMoreThan40msOfCaptureGoes()
    {
        m_Sound->setAccepting(true);
        int32_t pcm[] = {0, 0};
        for (int k = 0; k < 10; k++) {
            m_Sound->block(k * 10 * kMs, pcm, 1, 48000, 2, 16, k * 10 * kMs);
        }
        m_Sound->dropStale();
        QCOMPARE(m_Sound->size(), 5);
        QCOMPARE(m_Sound->poll()->captureNs, 50 * kMs);
    }

    void theOverlaySaysWhatWasLostDiscardedAndPastDue()
    {
        QCOMPARE(HostSound::countsLine(3, 12, 1), QString("3 lost, 12 discarded joining, 1 past due"));
        QCOMPARE(HostSound::countsLine(0, 0, 0), QString("0 lost, 0 discarded joining, 0 past due"));
    }

    void theCountsAreEachSessionsOwn()
    {
        auto sessions = std::make_shared<std::atomic<int>>(1);
        m_Sound->setReceiver({[] { return true; }, [] { return false; }, [] { return QString("playing"); },
                              [sessions] { return sessions->load(); }});
        // The writer sees the session once: its own counts (past due, jumps) start again with it.
        QVERIFY(m_Sound->takeNewSession());
        QVERIFY(!m_Sound->takeNewSession());
        m_Sound->lost(1, 480);
        m_Sound->joinDiscarded(2, 480);
        m_Sound->joinDiscarded(3, 480);
        QCOMPARE(m_Sound->lostBlocks(), 1);
        QCOMPARE(m_Sound->joinDiscards(), 2);
        // A new session (a re-subscribe, a rejoin) counts from nothing, not on from the last.
        *sessions = 2;
        m_Sound->lost(4, 480);
        QCOMPARE(m_Sound->lostBlocks(), 1);
        QCOMPARE(m_Sound->joinDiscards(), 0);
        QVERIFY(m_Sound->takeNewSession());
        QVERIFY(!m_Sound->takeNewSession());
    }

    void theWriterSeesTheQueuesEndsAndCutsAtAMark()
    {
        auto sessions = std::make_shared<std::atomic<int>>(1);
        m_Sound->setReceiver({[] { return true; }, [] { return false; }, [] { return QString("playing"); },
                              [sessions] { return sessions->load(); }});
        m_Sound->setAccepting(true);
        QCOMPARE(m_Sound->peekCaptureNs(), CaptureSchedule::kNoCapture);
        QCOMPARE(m_Sound->newestCaptureNs(), CaptureSchedule::kNoCapture);
        int32_t pcm[] = {0, 0, 0, 0};
        for (qint64 c = 10; c <= 50; c += 10) {
            m_Sound->block(c, pcm, 2, 48000, 2, 16, 9);
        }
        QCOMPARE(m_Sound->peekCaptureNs(), 10LL);
        QCOMPARE(m_Sound->newestCaptureNs(), 50LL);
        // A cut to 30: the blocks before it go, 30 itself stays.
        QCOMPARE(m_Sound->dropBefore(30), 2);
        QCOMPARE(m_Sound->peekCaptureNs(), 30LL);
        QCOMPARE(m_Sound->size(), 3);
        // A mark past everything queued drops it all.
        QCOMPARE(m_Sound->dropBefore(1000), 3);
        QCOMPARE(m_Sound->peekCaptureNs(), CaptureSchedule::kNoCapture);
        QCOMPARE(m_Sound->newestCaptureNs(), 50LL);
        // Cleared, or a new session: no newest.
        m_Sound->clear();
        QCOMPARE(m_Sound->newestCaptureNs(), CaptureSchedule::kNoCapture);
        m_Sound->block(60, pcm, 2, 48000, 2, 16, 9);
        QCOMPARE(m_Sound->newestCaptureNs(), 60LL);
        *sessions = 2;
        m_Sound->lost(70, 480);
        QCOMPARE(m_Sound->newestCaptureNs(), CaptureSchedule::kNoCapture);
    }

    void itSaysTheWriterIsSettlingOnlyWhileItTakesBlocks()
    {
        QVERIFY(!m_Sound->settling());
        m_Sound->setAccepting(true);
        m_Sound->setSettling(true);
        QVERIFY(m_Sound->settling());
        m_Sound->setSettling(false);
        QVERIFY(!m_Sound->settling());
        m_Sound->setSettling(true);
        m_Sound->setAccepting(false);
        QVERIFY(!m_Sound->settling());
        m_Sound->setAccepting(true);
        QVERIFY(!m_Sound->settling());
    }

    void withNoReceiverItIsMoonlightsSound()
    {
        QVERIFY(!m_Sound->playing());
        QVERIFY(!m_Sound->starting());
        QCOMPARE(m_Sound->status(), QString("Moonlight's sound (StrmQt's sound did not start)"));
    }

    void theReceiversBlocksReachTheWriter()
    {
        TestIdentity identity = TestIdentity::make("StrmQt");
        FakeStrmQt server(identity);
        FakeAudioHost host;
        server.setAudioHost([&host] { return host.subscribe(); });
        const QString token = server.pairDevice();
        const QString fingerprint = CertPin::fetch("127.0.0.1", server.port(), 2000);
        StrmQtAudio::Env env = StrmQtAudio::Env::defaults();
        env.subscriber = StrmQtAudio::subscriberFor("127.0.0.1", server.port(), fingerprint, token);
        m_Sound->setAccepting(true);
        std::unique_ptr<StrmQtAudio> audio = StrmQtAudio::start(
                "127.0.0.1", Can::pc(), "auto", m_Sound.get(), [] { return StrmQtAudio::kNoTime; },
                [s = m_Sound.get()] { return s->delayNs(); }, env);
        QVERIFY(audio);
        m_Sound->setAudio(audio.get());
        QVERIFY(m_Sound->starting());
        QVERIFY(host.hello());
        host.sendBlock(0, 7 * kMs, 100);
        WAIT_FOR(m_Sound->size() == 1, 5000);
        QVERIFY(m_Sound->playing());
        QVERIFY(!m_Sound->starting());
        QCOMPARE(m_Sound->status(), QString("PCM 16-bit 48 kHz from StrmQt"));
        std::unique_ptr<HostSound::Block> b = m_Sound->poll();
        QCOMPARE(b->captureNs, 7 * kMs);
        QCOMPARE(b->channels, 2);
        QCOMPARE(b->pcm[0], 100.0f / 32768);
        m_Sound->setAudio(nullptr);
        audio->stop();
    }
};

int runHostSoundTests(int argc, char** argv)
{
    HostSoundTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_hostsound.moc"
