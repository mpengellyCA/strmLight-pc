// The host's own sound in capture time: the rest of Android's
// CaptureScheduleTest (58811a9d; jumpFrames, stillResyncing, starvedResyncs
// and mayDecideJoin are in tst_sync) and its DriftTrimTest. The PC's sink is
// always float, so the 16-bit track's tests (toPcm16, wantsFloat, the 16-bit
// crossfade) have no PC counterpart; their float halves are here.
#include "capturehelpers.h"
#include "drifttrim.h"
#include "javarandom.h"

#include <QTest>

#include <cmath>
#include <limits>
#include <vector>

using namespace StrmQt;

namespace {

constexpr qint64 MS = 1'000'000;
constexpr int RATE = 48000;
constexpr int FRAMES = 480; // 10 ms blocks
constexpr int JUMP_MS = 20;

std::vector<float> constant(int frames, int channels, float v)
{
    return std::vector<float>(size_t(frames * channels), v);
}

std::vector<int32_t> tone(int start, int frames)
{
    std::vector<int32_t> pcm(size_t(frames * 2));
    for (int i = 0; i < frames; i++) {
        const int32_t v = int32_t(std::floor(1'000'000'000.0 * std::sin(2 * M_PI * 440 * (start + i) / RATE) + 0.5));
        pcm[size_t(2 * i)] = v;
        pcm[size_t(2 * i + 1)] = v;
    }
    return pcm;
}

struct Result
{
    double worstEarly = 0; // worst |error| in ms before the 'settledAfter' mark
    double worstLate = 0;  // worst |error| in ms from 'settledAfter' on
    double worstEver = 0;
    double maxPpm = 0;
    double lastOverOneMs = 0; // seconds at which |error| was last >= 1 ms
};

// A DAC 120 ppm fast. error (late positive) = what the writer has put out
// beyond what the DAC consumed, against a fixed target buffer.
Result simulate(double startErrorMs, double noiseMs, double seconds, double maxPpm, double settledAfter)
{
    DriftTrim trim(2, RATE, maxPpm);
    JavaRandom random(7);
    const int buffer = 4800;
    double cumOut = buffer;
    double ratio = 1;
    std::vector<int32_t> out(size_t((FRAMES + 4) * 2));
    Result r;
    const int blocks = int(seconds * RATE / FRAMES);
    for (int k = 0; k < blocks; k++) {
        const double t = double(k) * FRAMES / RATE;
        const double dacPos = t * RATE * 1.00012;
        const double errFrames = (cumOut - dacPos) / ratio - buffer + startErrorMs * RATE / 1000.0;
        const double trueMs = errFrames * 1000.0 / RATE;
        const double measuredMs = trueMs + (noiseMs == 0 ? 0 : (random.nextDouble() * 2 - 1) * noiseMs);
        const double abs = std::abs(trueMs);
        r.worstEver = std::max(r.worstEver, abs);
        if (t < settledAfter) {
            r.worstEarly = std::max(r.worstEarly, abs);
        } else {
            r.worstLate = std::max(r.worstLate, abs);
        }
        if (abs >= 1) {
            r.lastOverOneMs = t;
        }
        const int n = trim.process(tone(k * FRAMES, FRAMES).data(), FRAMES, out.data(), measuredMs * 1e6);
        r.maxPpm = std::max(r.maxPpm, std::abs(trim.ppm()));
        ratio = double(n) / FRAMES;
        cumOut += n;
    }
    return r;
}

} // namespace

class CaptureTest : public QObject
{
    Q_OBJECT

private slots:
    // --- CaptureSchedule ---

    void dueIsCaptureTimePlusDelay()
    {
        const qint64 capture = 5'000 * MS;
        // A block's first frame is due D after it was captured; frame f, f/rate later.
        QCOMPARE(CaptureSchedule::dueHostNs(capture, 0, 48000, 300 * MS), capture + 300 * MS);
        QCOMPARE(CaptureSchedule::dueHostNs(capture, 480, 48000, 300 * MS), capture + 10 * MS + 300 * MS);
        QCOMPARE(CaptureSchedule::hostNs(capture, 441, 44100), capture + 10 * MS);
        QCOMPARE(CaptureSchedule::hostNs(capture, 1, 48000), capture + 1'000'000'000LL / 48000);
        // No base: the time is the block's own, whatever came before.
        QCOMPARE(CaptureSchedule::hostNs(capture, 0, 96000), capture);
        // PC only: a capture time at the top of the range saturates rather than overflowing.
        QCOMPARE(CaptureSchedule::dueHostNs(std::numeric_limits<qint64>::max() - 1, 480, 48000, 300 * MS),
                 std::numeric_limits<qint64>::max());
    }

    void lateIsArrivalMinusCapture()
    {
        QCOMPARE(CaptureSchedule::lateNs(5'012 * MS, 5'000 * MS), 12 * MS);
        // An arrival "before" its capture is a clock estimate off by a little: on time, not early.
        QCOMPARE(CaptureSchedule::lateNs(4'999 * MS, 5'000 * MS), qint64(0));
        CaptureLateness s(30);
        QVERIFY(!s.lateKnown());
        const qint64 local = 1'000 * MS;
        for (int i = 0; i < CaptureLateness::kMinSamples; i++) {
            const qint64 capture = 5'000 * MS + i * 10 * MS;
            // Half arrive 8 ms after capture, half 20 ms after.
            s.arrived(capture, capture + (i % 2 == 0 ? 8 : 20) * MS, local + i * 10 * MS);
        }
        QVERIFY(s.lateKnown());
        const std::vector<qint64> late = s.latePercentilesNs(local + 500 * MS, {0.25, 0.95});
        QCOMPARE(late.at(0), 8 * MS);
        QCOMPARE(late.at(1), 20 * MS);
    }

    void aStepInCaptureTimeIsAResync()
    {
        const qint64 capture = 5'000 * MS;
        QVERIFY(!CaptureSchedule::isStep(capture, 480, 48000, capture + 10 * MS));
        // The host's timeline slews by ppm: far under a millisecond a block.
        QVERIFY(!CaptureSchedule::isStep(capture, 480, 48000, capture + 10 * MS + 2'000));
        QVERIFY(CaptureSchedule::isStep(capture, 480, 48000, capture + 15 * MS));
        QVERIFY(CaptureSchedule::isStep(capture, 480, 48000, capture + 5 * MS));
        // Blocks lost and counted, not concealed: the next one is far on.
        QVERIFY(CaptureSchedule::isStep(capture, 480, 48000, capture + 700 * MS));
        // Nothing before it: not a step.
        QVERIFY(!CaptureSchedule::isStep(CaptureSchedule::kNoCapture, 0, 48000, capture));
        // PC only: times at opposite ends of the range are a step, not an overflow.
        QVERIFY(CaptureSchedule::isStep(std::numeric_limits<qint64>::max() - 1, 480, 48000,
                                        std::numeric_limits<qint64>::min() + 1));
        QVERIFY(CaptureSchedule::isStep(std::numeric_limits<qint64>::min() + 1, 480, 48000,
                                        std::numeric_limits<qint64>::max()));
    }

    void aBlockHeardWhollyLateIsPastDue()
    {
        // 10 ms at 48 kHz: past due once its last frame would be heard late.
        QVERIFY(!CaptureSchedule::pastDue(0, 480, 48000));
        QVERIFY(!CaptureSchedule::pastDue(9 * MS, 480, 48000));
        QVERIFY(CaptureSchedule::pastDue(10 * MS, 480, 48000));
        QVERIFY(CaptureSchedule::pastDue(600 * MS, 480, 48000));
        QVERIFY(!CaptureSchedule::pastDue(-50 * MS, 480, 48000));
    }

    void theCrossfadeNeverOutgrowsItsBuffer()
    {
        // 20 ms at the host's rates, but never more than the writer's buffer holds, whatever rate
        // a session claims.
        QCOMPARE(CaptureSchedule::crossfadeFrames(48000, 20, 1920), 960);
        QCOMPARE(CaptureSchedule::crossfadeFrames(96000, 20, 1920), 1920);
        QCOMPARE(CaptureSchedule::crossfadeFrames(384000, 20, 1920), 1920);
        QCOMPARE(CaptureSchedule::crossfadeFrames(768000, 20, 1920), 1920);
    }

    void aRateChangeRebuildsTheSink()
    {
        QVERIFY(!CaptureSchedule::needsNewSink(48000, 2, 48000, 2));
        QVERIFY(CaptureSchedule::needsNewSink(48000, 2, 44100, 2));
        QVERIFY(CaptureSchedule::needsNewSink(48000, 2, 48000, 3));
        QVERIFY(CaptureSchedule::needsNewSink(44100, 3, 48000, 2));
    }

    void samplesAreScaledToFloat()
    {
        const int32_t in[] = {0, 1 << 30, -(1 << 30), std::numeric_limits<int32_t>::min(), 0x12345600, -0x12345600, 1 << 8};
        float out[7];
        CaptureSchedule::toFloat(in, 7, out);
        QCOMPARE(out[0], 0.0f);
        QCOMPARE(out[1], 0.5f);
        QCOMPARE(out[2], -0.5f);
        QCOMPARE(out[3], -1.0f);
        // 24 bits are kept exactly.
        QCOMPARE(double(out[4]), 0x12345600 / 2147483648.0);
        QCOMPARE(double(out[5]), -0x12345600 / 2147483648.0);
        QCOMPARE(double(out[6]), 1 / 8388608.0);
    }

    void switchingSourcesCrossfades()
    {
        const int f = 960; // 20 ms at 48 kHz
        Crossfade fade(f, 2);
        QVERIFY(!fade.active());
        // The old source's next 20 ms, at -0.3, into the new one's, at +0.3.
        fade.start(constant(f, 2, -0.3f).data(), f, 2, f);
        QVERIFY(fade.active());
        const std::vector<float> in = constant(f + 100, 2, 0.3f);
        std::vector<float> out(in.size());
        QCOMPARE(fade.mix(in.data(), f + 100, true, out.data()), f);
        QVERIFY(!fade.active());
        // From the old to the new: every step in between, no jump, both channels alike.
        QVERIFY(out[0] < -0.297f);
        QVERIFY(out[size_t((f - 1) * 2)] > 0.297f);
        QVERIFY(std::abs(out[size_t((f / 2) * 2)]) < 0.001f);
        for (size_t i = 1; i < size_t(f); i++) {
            QVERIFY(out[i * 2] >= out[(i - 1) * 2]);
            QVERIFY(out[i * 2] - out[(i - 1) * 2] <= 2 * 0.6f / f);
            QCOMPARE(out[i * 2 + 1], out[i * 2]);
        }
        // Once it is over, what comes is written as it is.
        QCOMPARE(fade.mix(in.data(), 10, true, out.data()), 0);
    }

    void theOldSourceFadesOverSilenceAndTheNewOneFadesIn()
    {
        const int f = 960;
        Crossfade fade(f, 2);
        // Only 5 ms of the old source were there: it fades over those.
        fade.start(constant(240, 2, 0.25f).data(), 240, 2, f);
        const std::vector<float> silence(480 * 2);
        std::vector<float> out(480 * 2);
        // The new source is not due yet: silence goes out, and the old one fades over it.
        QCOMPARE(fade.mix(silence.data(), 480, false, out.data()), 240);
        QVERIFY(out[0] > 0.247f);
        QVERIFY(out[239 * 2] < 0.003f);
        QVERIFY(fade.active());
        // Silence after the tail is not faded: nothing to do.
        QCOMPARE(fade.mix(silence.data(), 480, false, out.data()), 0);
        // The new source, when it comes, rises from silence over 20 ms.
        const std::vector<float> in = constant(f, 2, 0.3f);
        std::vector<float> got(size_t(f * 2));
        QCOMPARE(fade.mix(in.data(), f, true, got.data()), f);
        QVERIFY(got[0] < 0.003f);
        QVERIFY(got[size_t((f - 1) * 2)] > 0.297f);
        QVERIFY(!fade.active());
    }

    void aCrossfadeCanBeTakenInParts()
    {
        const int f = 960;
        Crossfade whole(f, 2), parts(f, 2);
        const std::vector<float> tail = constant(f, 2, -0.15f);
        whole.start(tail.data(), f, 2, f);
        parts.start(tail.data(), f, 2, f);
        const std::vector<float> in = constant(f, 2, 0.2f);
        std::vector<float> a(size_t(f * 2)), b(size_t(f * 2));
        whole.mix(in.data(), f, true, a.data());
        for (int i = 0; i < 4; i++) {
            QCOMPARE(parts.mix(in.data() + i * 240 * 2, 240, true, b.data() + i * 240 * 2), 240);
        }
        QVERIFY(a == b);
    }

    void aNewSinkDropsTheOldSourcesTail()
    {
        const int f = 960;
        Crossfade fade(f, 3);
        fade.start(constant(f, 2, -0.3f).data(), f, 2, f);
        // The new source needs a 2.1 sink at 44.1 kHz: the old sound cannot go into it.
        fade.restartFadeIn(3, 882);
        const std::vector<float> in = constant(882, 3, 0.3f);
        std::vector<float> out(882 * 3);
        QCOMPARE(fade.mix(in.data(), 882, true, out.data()), 882);
        QVERIFY(out[0] >= 0 && out[0] < 0.003f);
        QVERIFY(out[881 * 3 + 2] > 0.297f);
        QVERIFY(!fade.active());
    }

    void aTailFadesOutFromItsOwnLevel()
    {
        const int f = 960;
        Crossfade fade(f, 2);
        // Moonlight's last 20 ms fade out at their own level under the new source's silence.
        fade.start(constant(f, 2, 0.5f).data(), f, 2, f);
        const std::vector<float> in = constant(f, 2, 0.0f);
        std::vector<float> out(size_t(f * 2));
        QCOMPARE(fade.mix(in.data(), f, true, out.data()), f);
        QVERIFY(std::abs(out[0] - 0.5f) <= 0.001f);
        QVERIFY(std::abs(out[size_t((f - 1) * 2)]) <= 0.001f);
    }

    // --- DriftTrim ---

    void aConstantDriftIsCancelled()
    {
        const Result r = simulate(0, 0, 150, 300, 60);
        QVERIFY2(r.worstEver < JUMP_MS, qPrintable(QString::number(r.worstEver)));
        QVERIFY2(r.lastOverOneMs < 60, qPrintable(QString::number(r.lastOverOneMs)));
        QVERIFY2(r.worstLate < 1, qPrintable(QString::number(r.worstLate)));
    }

    void aTenMsStartIsCancelled()
    {
        const Result r = simulate(10, 0, 200, 300, 120);
        QVERIFY2(r.worstEver <= JUMP_MS, qPrintable(QString::number(r.worstEver)));
        QVERIFY2(r.lastOverOneMs < 120, qPrintable(QString::number(r.lastOverOneMs)));
    }

    void noisyMeasurementStaysCalm()
    {
        const Result r = simulate(0, 1, 240, 300, 120);
        QVERIFY2(r.maxPpm <= 300, qPrintable(QString::number(r.maxPpm)));
        QVERIFY2(r.worstLate < 2, qPrintable(QString::number(r.worstLate)));
    }

    void neverExceedsTheCap()
    {
        DriftTrim trim(2, RATE, 50);
        std::vector<int32_t> out(size_t((FRAMES + 4) * 2));
        for (int k = 0; k < 500; k++) {
            const double err = (k % 2 == 0 ? 1 : -1) * 50e6 * (k < 250 ? 1 : -1);
            const int n = trim.process(tone(k * FRAMES, FRAMES).data(), FRAMES, out.data(), err);
            QVERIFY(std::abs(trim.ppm()) <= 50);
            QVERIFY(n <= FRAMES * (1 + 50e-6) + 2);
            QVERIFY(n >= FRAMES * (1 - 50e-6) - 2);
        }
        trim.setMaxPpm(10);
        trim.process(tone(0, FRAMES).data(), FRAMES, out.data(), 50e6);
        QVERIFY(std::abs(trim.ppm()) <= 10);
    }

    // PC only (Android's tests leave it open): while the cap holds the ppm, the integral stays
    // put, so once the error is gone the trim lets go at once rather than pulling the other way.
    void aLongClampDoesNotWindUp()
    {
        DriftTrim trim(2, RATE, 50);
        std::vector<int32_t> out(size_t((FRAMES + 4) * 2));
        for (int k = 0; k < 1000; k++) { // 10 s at 50 ms late, far past the cap
            trim.process(tone(k * FRAMES, FRAMES).data(), FRAMES, out.data(), 50e6);
        }
        QCOMPARE(trim.ppm(), -50.0);
        trim.process(tone(0, FRAMES).data(), FRAMES, out.data(), 0);
        QVERIFY2(std::abs(trim.ppm()) < 1, qPrintable(QString::number(trim.ppm())));
    }

    void lateMeansFewerFrames()
    {
        DriftTrim trim(2, RATE, 1000);
        std::vector<int32_t> out(size_t((FRAMES + 4) * 2));
        qint64 total = 0;
        for (int k = 0; k < 200; k++) {
            total += trim.process(tone(k * FRAMES, FRAMES).data(), FRAMES, out.data(), 5e6);
        }
        QVERIFY(trim.ppm() < 0);
        QVERIFY(total < 200LL * FRAMES);
    }

    void zeroMaxPpmPassesThrough()
    {
        DriftTrim trim(2, RATE, 0);
        const std::vector<int32_t> in = tone(0, FRAMES);
        std::vector<int32_t> out(size_t((FRAMES + 4) * 2));
        QCOMPARE(trim.process(in.data(), FRAMES, out.data(), 9e6), FRAMES);
        for (size_t i = 0; i < in.size(); i++) {
            QCOMPARE(out[i], in[i]);
        }
        QCOMPARE(trim.ppm(), 0.0);
    }

    void isContinuousAcrossBlocks()
    {
        DriftTrim trim(2, RATE, 1000);
        std::vector<int32_t> out(size_t((FRAMES + 4) * 2));
        qint64 previous = 0;
        bool first = true;
        qint64 biggest = 0;
        for (int p = 0; p < 200; p++) {
            // an early error of 5 ms: pushes the ratio well above 1 (hundreds of ppm)
            const int n = trim.process(tone(p * FRAMES, FRAMES).data(), FRAMES, out.data(), -5e6);
            for (size_t i = 0; i < size_t(n); i++) {
                if (!first) {
                    biggest = std::max(biggest, std::abs(qint64(out[2 * i]) - previous));
                }
                first = false;
                previous = out[2 * i];
                QCOMPARE(out[2 * i + 1], out[2 * i]);
            }
        }
        // 440 Hz at 1e9 moves at most 2*pi*440*1e9/48000 = 5.8e7 a frame.
        QVERIFY2(biggest < 60'000'000LL, qPrintable(QString::number(biggest)));
    }

    void outputLengthTracksTheRatio()
    {
        DriftTrim trim(2, RATE, 1000);
        std::vector<int32_t> out(size_t((FRAMES + 4) * 2));
        qint64 total = 0;
        double expected = 0;
        for (int p = 0; p < 2000; p++) {
            total += trim.process(tone(p * FRAMES, FRAMES).data(), FRAMES, out.data(), -2e6);
            expected += FRAMES * (1 + trim.ppm() / 1e6);
        }
        QVERIFY(std::abs(trim.ppm()) > 100);
        QVERIFY(std::abs(expected - double(total)) <= 2);
    }

    void partOfABlockIsTrimmed()
    {
        DriftTrim trim(2, RATE, 300);
        const std::vector<int32_t> in = tone(0, FRAMES);
        std::vector<int32_t> out(size_t((FRAMES + 4) * 2));
        const int n = trim.process(in.data(), 200, out.data(), -2e6);
        QVERIFY(std::abs(n - 200) <= 1);
        QCOMPARE(out[0], in[0]);
        QCOMPARE(out[1], in[1]);
    }

    void aNaNErrorIsTakenAsZero()
    {
        DriftTrim trim(2, RATE, 300);
        std::vector<int32_t> out(size_t((FRAMES + 4) * 2));
        trim.process(tone(0, FRAMES).data(), FRAMES, out.data(), std::nan(""));
        QCOMPARE(trim.ppm(), 0.0);
        trim.process(tone(FRAMES, FRAMES).data(), FRAMES, out.data(), 1e6);
        QVERIFY(trim.ppm() < 0);
    }

    void resetForgetsTheLastBlock()
    {
        DriftTrim trim(2, RATE, 300);
        std::vector<int32_t> out(size_t((FRAMES + 4) * 2));
        trim.process(tone(0, FRAMES).data(), FRAMES, out.data(), 0);
        trim.reset();
        const std::vector<int32_t> in = tone(100000, FRAMES);
        const int n = trim.process(in.data(), FRAMES, out.data(), 0);
        QVERIFY(n >= FRAMES - 1);
        QCOMPARE(out[0], in[0]);
        QCOMPARE(out[1], in[1]);
    }

    void floatMatchesInt()
    {
        DriftTrim ints(2, RATE, 300), floats(2, RATE, 300);
        std::vector<int32_t> out(size_t((FRAMES + 4) * 2));
        std::vector<float> outF(size_t((FRAMES + 4) * 2));
        std::vector<float> inF(size_t(FRAMES * 2));
        JavaRandom random(12);
        for (int p = 0; p < 300; p++) {
            // 24-bit sound, as a float sink gets it: full scale ±2^31 as ±1.
            std::vector<int32_t> in = tone(p * FRAMES, FRAMES);
            for (size_t i = 0; i < in.size(); i++) {
                in[i] = (in[i] + (random.nextInt(1 << 20) - (1 << 19))) & ~0xff;
                inF[i] = float(in[i] / 2147483648.0);
            }
            const double errorNs = (p < 100 ? -3e6 : 2e6) + random.nextGaussian() * 2e5;
            if (p == 150) {
                ints.reset();
                floats.reset();
            }
            const int n = ints.process(in.data(), FRAMES, out.data(), errorNs);
            const int nF = floats.process(inF.data(), FRAMES, outF.data(), errorNs);
            QCOMPARE(nF, n);
            QCOMPARE(floats.ppm(), ints.ppm());
            for (size_t i = 0; i < size_t(n * 2); i++) {
                const double lsb = std::abs(out[i] - outF[i] * 2147483648.0) / 65536;
                QVERIFY2(lsb <= 1, qPrintable(QString("block %1 sample %2: %3 LSB off").arg(p).arg(i).arg(lsb)));
            }
        }
        // Part of a block, and pass-through at 0 ppm, alike.
        floats.setMaxPpm(0);
        ints.setMaxPpm(0);
        const std::vector<int32_t> in = tone(0, FRAMES);
        for (size_t i = 0; i < in.size(); i++) {
            inF[i] = float(in[i] / 2147483648.0);
        }
        QCOMPARE(floats.process(inF.data(), 200, outF.data(), 1e6), ints.process(in.data(), 200, out.data(), 1e6));
        QCOMPARE(outF[399], inF[399]);
    }
};

int runCaptureTests(int argc, char** argv)
{
    CaptureTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_capture.moc"
