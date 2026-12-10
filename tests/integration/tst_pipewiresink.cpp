// StrmQt fork: the PipeWire sink against a private PipeWire with a null sink.
#include "pipewiresink.h"
#include "privatepipewire.h"

#include "monotonic.h"

#include <QElapsedTimer>
#include <QTest>

#include <memory>
#include <thread>
#include <vector>

using namespace StrmQt;

namespace {

constexpr qint64 MS = 1'000'000LL;
constexpr int RATE = 48000;
constexpr int CH = 2;
constexpr int PACKET = 240;

struct Stamp
{
    qint64 frame;
    qint64 heardNs;
    qint64 readAt;
};

// Keeps `aheadFrames` written ahead of what PipeWire has taken, for `ms`,
// and reads the sink's timestamp every 10 ms.
std::vector<Stamp> play(PipeWireSink& sink, int ms, qint64 aheadFrames, qint64* written)
{
    std::vector<float> pcm(size_t(PACKET * CH), 0.0f);
    std::vector<Stamp> stamps;
    QElapsedTimer t;
    t.start();
    qint64 lastStamp = -1;
    while (t.elapsed() < ms) {
        while (*written - sink.playbackHead() < aheadFrames) {
            for (int i = 0; i < PACKET; i++) {
                pcm[size_t(i * CH)] = pcm[size_t(i * CH + 1)] = float((*written + i) % 100) / 1000.0f;
            }
            int n = sink.write(pcm.data(), PACKET);
            if (n <= 0) {
                return stamps;
            }
            *written += n;
        }
        if (t.elapsed() / 10 != lastStamp) {
            lastStamp = t.elapsed() / 10;
            Stamp s;
            if (sink.timestamp(s.frame, s.heardNs)) {
                s.readAt = nowNs();
                stamps.push_back(s);
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return stamps;
}

}

class PipeWireSinkTest : public QObject
{
    Q_OBJECT

    std::unique_ptr<PrivatePipeWire> m_PipeWire;

    std::unique_ptr<PipeWireSink> openLinked()
    {
        auto sink = std::make_unique<PipeWireSink>(RATE, CH, PACKET);
        if (!sink->open()) {
            return nullptr;
        }
        if (!m_PipeWire->link("StrmLight")) {
            return nullptr;
        }
        return sink;
    }

private slots:
    void init()
    {
        if (!PrivatePipeWire::isolated()) {
            QSKIP("no private PipeWire");
        }
        m_PipeWire = std::make_unique<PrivatePipeWire>();
        QString why;
        QVERIFY2(m_PipeWire->start(&why), qPrintable(why));
    }

    void cleanup() { m_PipeWire.reset(); }

    void itPlaysAtTheGraphsRate()
    {
        auto sink = openLinked();
        QVERIFY(sink);
        qint64 written = 0;
        play(*sink, 500, 2400, &written);
        qint64 head0 = sink->playbackHead();
        qint64 t0 = nowNs();
        play(*sink, 2000, 2400, &written);
        double rate = double(sink->playbackHead() - head0) * 1e9 / double(nowNs() - t0);
        QVERIFY2(std::abs(rate - RATE) < RATE * 0.03, qPrintable(QString("took %1 frames/s").arg(rate)));
        QVERIFY(!sink->failed());
        QCOMPARE(sink->underruns(), 0);
    }

    void itsTimestampsSayWhenEachFrameIsHeard()
    {
        auto sink = openLinked();
        QVERIFY(sink);
        qint64 written = 0;
        play(*sink, 500, 2400, &written);
        std::vector<Stamp> stamps = play(*sink, 2000, 2400, &written);
        QVERIFY(stamps.size() > 100);
        for (const Stamp& s : stamps) {
            // A frame is heard after it is taken, and not long after: the
            // null sink has no device delay, the converter and queue little.
            qint64 ahead = s.heardNs - s.readAt;
            QVERIFY2(ahead > -30 * MS && ahead < 100 * MS, qPrintable(QString("heard %1 ms from now").arg(ahead / 1e6)));
        }
        // Frames are heard at the rate they are played.
        const Stamp& a = stamps.front();
        const Stamp& b = stamps.back();
        qint64 byFrames = (b.frame - a.frame) * 1'000'000'000LL / RATE;
        qint64 byClock = b.heardNs - a.heardNs;
        QVERIFY2(std::abs(byFrames - byClock) < 3 * MS,
                 qPrintable(QString("%1 ms of frames heard over %2 ms").arg(byFrames / 1e6).arg(byClock / 1e6)));
    }

    void runningDryCountsAnUnderrunOnlyOnceItHasBegun()
    {
        auto sink = openLinked();
        QVERIFY(sink);
        // Silence before the first write is no underrun.
        QTest::qWait(300);
        QCOMPARE(sink->underruns(), 0);
        qint64 written = 0;
        play(*sink, 500, 2400, &written);
        QTest::qWait(200); // nothing written
        QVERIFY(sink->underruns() > 0);
        QVERIFY(!sink->failed());
    }

    void whenPipeWireGoesAwayTheSinkHasFailed()
    {
        auto sink = openLinked();
        QVERIFY(sink);
        qint64 written = 0;
        play(*sink, 500, 2400, &written);
        QVERIFY(!sink->failed());
        m_PipeWire->stop();
        QTRY_VERIFY_WITH_TIMEOUT(sink->failed(), 2000);
        // And a write does not hang on a ring nobody takes from.
        std::vector<float> second(size_t(RATE * CH), 0.0f);
        QElapsedTimer t;
        t.start();
        sink->write(second.data(), RATE);
        QVERIFY2(t.elapsed() < 500, qPrintable(QString("write took %1 ms").arg(t.elapsed())));
    }

    void withNoPipeWireTheSinkFails()
    {
        m_PipeWire->stop();
        auto sink = std::make_unique<PipeWireSink>(RATE, CH, PACKET);
        if (sink->open()) {
            QTRY_VERIFY_WITH_TIMEOUT(sink->failed(), 2000);
        }
    }

    void itsRouteIsTheDeviceItIsLinkedTo()
    {
        auto sink = std::make_unique<PipeWireSink>(RATE, CH, PACKET);
        QVERIFY(sink->open());
        QCOMPARE(sink->route(), QString("other")); // linked to nothing yet
        struct
        {
            const char* sink;
            const char* route;
        } cases[] = {{"alsa_output.strmlight-test.hdmi-stereo", "hdmi"},
                     {"strmlight-test-bt", "bt"},
                     {"strmlight-test-speaker", "speaker"},
                     {"strmlight-test-null", "other"}};
        QString linked;
        for (auto c : cases) {
            if (!linked.isEmpty()) {
                QVERIFY(m_PipeWire->unlink("StrmLight", linked));
            }
            QVERIFY2(m_PipeWire->link("StrmLight", 3000, c.sink), c.sink);
            linked = c.sink;
            QTRY_COMPARE_WITH_TIMEOUT(sink->route(), QString(c.route), 2000);
        }
    }

    void aSinkStoppedWhilePlayingIsFreedPromptly()
    {
        auto sink = openLinked();
        QVERIFY(sink);
        qint64 written = 0;
        play(*sink, 300, 2400, &written);
        QElapsedTimer t;
        t.start();
        sink.reset();
        QVERIFY(t.elapsed() < 1000);
    }
};

int runPipeWireSinkTests(int argc, char** argv)
{
    PipeWireSinkTest t;
    return QTest::qExec(&t, argc, argv);
}

#include "tst_pipewiresink.moc"
