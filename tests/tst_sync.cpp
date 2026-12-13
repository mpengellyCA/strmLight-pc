#include "capturehelpers.h"
#include "delaymove.h"
#include "modeplayhead.h"
#include "glideplan.h"
#include "joingate.h"
#include "latencystats.h"
#include "mediaschedule.h"
#include "pictureglide.h"
#include "planfloor.h"
#include "rebuildatd.h"
#include "routeoffset.h"
#include "synctunables.h"
#include "timepacket.h"
#include "timestretch.h"
#include "javarandom.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTest>

#include <cmath>
#include <limits>

using namespace StrmQt;

namespace {

constexpr qint64 MS = 1'000'000LL;
constexpr qint64 S = 1'000'000'000LL;
constexpr qint64 T = 50'000'000'000LL;
const double RISE = 1 / 0.97 - 1;
const double FALL = 1 - 1 / 1.03;
const std::optional<DelayMove> none;

qint64 jround(double x)
{
    return qint64(std::floor(x + 0.5));
}

// 5 ms packets sent from host time `base` on, each taking `fastest` plus up to `queue` to arrive.
qint64 stream(MediaSchedule& schedule, qint64 base, qint64 offset, qint64 fastest, qint64 queue,
              int packets, qint64 fromTs)
{
    JavaRandom random(3);
    qint64 local = 0;
    for (int i = 0; i < packets; i++) {
        qint64 ts = fromTs + 5LL * i;
        qint64 hostArrival = base + ts * MS + fastest + (random.nextInt(3) == 0 ? qint64(random.nextDouble() * queue) : 0);
        local = hostArrival - offset;
        schedule.arrived(ts * MS, hostArrival, local);
    }
    return local;
}

// 5 ms packets, each `late` after the fastest, but every 100th the fastest, so the base is known.
qint64 steady(MediaSchedule& schedule, int from, int packets, qint64 late)
{
    qint64 local = 0;
    for (int i = from; i < from + packets; i++) {
        qint64 ts = 5LL * i * MS;
        local = 1'000'000'000LL + ts + (i % 100 == 0 ? 0 : late);
        schedule.arrived(ts, local + 50 * MS, local);
    }
    return local;
}


std::optional<PictureTarget> target(std::optional<int> pictureMs, std::optional<bool> lipSync)
{
    QByteArray json = "{\"pictureMs\":" + (pictureMs ? QByteArray::number(*pictureMs) : QByteArray("\"x\""))
                      + ",\"lipSync\":" + (lipSync ? QByteArray(*lipSync ? "true" : "false") : QByteArray("null")) + "}";
    return PictureTarget::fromJson(QJsonDocument::fromJson(json).object());
}


// --- TimeStretch helpers ---

constexpr int RATE = 48000;

template <typename T>
std::vector<T> concat(std::vector<T> a, const std::vector<T>& b)
{
    a.insert(a.end(), b.begin(), b.end());
    return a;
}

// Feeds `pcm` in 1000-frame pieces at `speed` and returns everything that came out, flush included.
std::vector<int16_t> run(TimeStretch& stretch, const std::vector<int16_t>& pcm, int channels, double speed)
{
    std::vector<int16_t> out;
    int frames = int(pcm.size()) / channels;
    for (int at = 0; at < frames; at += 1000) {
        int n = std::min(1000, frames - at);
        out = concat(out, stretch.process(pcm.data(), at, n, speed));
    }
    return concat(out, stretch.flush());
}

std::vector<int16_t> sine(double hz, double seconds, int channels)
{
    int frames = int(RATE * seconds);
    std::vector<int16_t> pcm(static_cast<size_t>(frames * channels));
    for (int i = 0; i < frames; i++) {
        int16_t v = int16_t(int(12000 * std::sin(2 * M_PI * hz * i / RATE)));
        for (int c = 0; c < channels; c++) {
            pcm[size_t(i * channels + c)] = v;
        }
    }
    return pcm;
}

int zeroCrossings(const std::vector<int16_t>& pcm, int channels)
{
    int count = 0;
    for (size_t i = 1; i < pcm.size() / size_t(channels); i++) {
        if ((pcm[(i - 1) * channels] < 0) != (pcm[i * channels] < 0)) {
            count++;
        }
    }
    return count;
}

// A ramp: each frame's value is its index, so a cut or a repeat shows.
std::vector<int16_t> ramp(int from, int frames)
{
    std::vector<int16_t> pcm(static_cast<size_t>(frames));
    for (int i = 0; i < frames; i++) {
        pcm[size_t(i)] = int16_t(from + i);
    }
    return pcm;
}

// `pcm` as float, full scale ±1.
std::vector<float> toFloat(const std::vector<int16_t>& pcm)
{
    std::vector<float> f(pcm.size());
    for (size_t i = 0; i < pcm.size(); i++) {
        f[i] = pcm[i] / 32768.0f;
    }
    return f;
}

}

// JUnit's assertEquals(message, expected, actual, delta).
#define NEAR(where, expected, actual, delta) \
    QVERIFY2(std::abs(double(expected) - double(actual)) <= (delta), \
             qPrintable(QString("%1: expected %2, got %3").arg(where).arg(double(expected), 0, 'g', 17).arg(double(actual), 0, 'g', 17)))

// Play together's clock and delay logic (app/strmqt/sync), ported with the
// Android client's tests under the same names.
class SyncTest : public QObject
{
    Q_OBJECT

private slots:
    // --- TimePacket ---

    void aRequestRoundTrips()
    {
        auto packet = TimePacket::parse(TimePacket::request(7, 123));
        QVERIFY(packet);
        QCOMPARE(packet->sequence, 7u);
        QCOMPARE(packet->t1, 123);
        QVERIFY(!packet->isReply);
    }

    void aReplyEchoesTheRequest()
    {
        auto request = TimePacket::parse(TimePacket::request(9, 456));
        QVERIFY(request);
        auto packet = TimePacket::parse(TimePacket::reply(*request, 10, 20, 99));
        QVERIFY(packet);
        QCOMPARE(packet->sequence, 9u);
        QCOMPARE(packet->t1, 456);
        QCOMPARE(packet->t2, 10);
        QCOMPARE(packet->t3, 20);
        QCOMPARE(packet->clockId, 99);
        QVERIFY(packet->isReply);
    }

    void badPacketsAreIgnored()
    {
        QByteArray good = TimePacket::request(1, 2);
        QVERIFY(TimePacket::parse(good));
        QVERIFY(!TimePacket::parse(good.left(47)));
        QVERIFY(!TimePacket::parse(good + '\0'));
        QByteArray magic = good;
        magic[3] = 'X';
        QVERIFY(!TimePacket::parse(magic));
        QByteArray version = good;
        version[4] = 2;
        QVERIFY(!TimePacket::parse(version));
        QByteArray kind = good;
        kind[5] = 3;
        QVERIFY(!TimePacket::parse(kind));
        QVERIFY(!TimePacket::parse(QByteArray()));
    }

    void theLayoutMatchesTheHost()
    {
        QByteArray bytes = TimePacket::request(1, 0x0102030405060708LL);
        QCOMPARE(bytes.size(), TimePacket::kSize);
        QCOMPARE(bytes.left(8), QByteArray::fromHex("5354515401010000"));
        QCOMPARE(bytes.mid(8, 4), QByteArray::fromHex("00000001"));
        QCOMPARE(bytes.mid(16, 8), QByteArray::fromHex("0102030405060708"));
    }
    // --- DelayMove ---

    // Every case and sample of the vector file StrmQt and the Android client
    // are checked against.
    void matchesTheSharedVectors()
    {
        QFile file(":/vectors/sync/delay-moves.json");
        QVERIFY(file.open(QIODevice::ReadOnly));
        QJsonArray cases = QJsonDocument::fromJson(file.readAll()).object().value("cases").toArray();
        QCOMPARE(cases.size(), 6);
        int checked = 0;
        for (const QJsonValue& c : cases) {
            QString name = c.toObject().value("name").toString();
            auto move = DelayMove::fromJson(c.toObject().value("move").toObject());
            QVERIFY2(move, qPrintable(name));
            for (const QJsonValue& v : c.toObject().value("samples").toArray()) {
                QJsonObject sample = v.toObject();
                bool ok = false;
                qint64 ns = sample.value("hostNs").toString().toLongLong(&ok);
                QVERIFY2(ok, qPrintable(name));
                QByteArray where = (name + " @" + QString::number(ns)).toUtf8();
                QVERIFY2(qAbs(move->delayAtMs(ns) - sample.value("delayMs").toDouble()) <= 1e-6, where);
                QVERIFY2(qAbs(move->speedAt(ns) - sample.value("speed").toDouble()) <= 1e-9, where);
                QVERIFY2(move->gliding(ns) == sample.value("gliding").toBool(), where);
                checked++;
            }
        }
        QCOMPARE(checked, 60);
    }

    void rateIsCapped()
    {
        DelayMove m(0, 100, 0, 9.0);
        DelayMove capped(0, 100, 0, 3.0);
        QCOMPARE(m.endHostNs(), capped.endHostNs());
        QVERIFY(qAbs(m.speedAt(1) - 0.97) < 1e-12);
        QJsonObject j{{"fromMs", 0.0}, {"toMs", 100.0}, {"atHostNs", "123456789012345678"}, {"ratePct", 9.0}};
        auto parsed = DelayMove::fromJson(j);
        QVERIFY(parsed);
        QCOMPARE(parsed->ratePct(), 3.0);
        QCOMPARE(parsed->atHostNs(), 123456789012345678LL);
    }

    void garbageIsNullAndHoldDoesNotMove()
    {
        QJsonObject j{{"fromMs", 0.0}, {"toMs", 100.0}, {"atHostNs", "soon"}};
        QVERIFY(!DelayMove::fromJson(j));
        j["atHostNs"] = 1.5;
        QVERIFY(!DelayMove::fromJson(j));
        DelayMove h = DelayMove::hold(250);
        QCOMPARE(h.delayAtMs(std::numeric_limits<qint64>::min()), 250.0);
        QCOMPARE(h.delayAtMs(std::numeric_limits<qint64>::max()), 250.0);
        QVERIFY(!h.gliding(0));
    }

    void aHugeAtHostNsParsesExactly()
    {
        QJsonObject j{{"fromMs", 0}, {"toMs", 10}, {"atHostNs", "9223372036854775000"}, {"ratePct", 3}};
        auto move = DelayMove::fromJson(j);
        QVERIFY(move);
        QCOMPARE(move->atHostNs(), 9223372036854775000LL);
    }

    // A move near either end of the int64 range must not overflow: endHostNs
    // saturates, and the delay is still the line's.
    void extremeAtHostNsDoNotOverflow()
    {
        DelayMove late(0, 100, std::numeric_limits<qint64>::max() - 1000, 3.0);
        QVERIFY(late.endHostNs() >= late.atHostNs());
        QCOMPARE(late.delayAtMs(0), 0.0);
        QVERIFY(late.gliding(std::numeric_limits<qint64>::max() - 10));
        DelayMove early(0, 100, std::numeric_limits<qint64>::min() + 1000, 3.0);
        QCOMPARE(early.delayAtMs(5'000'000'000LL), 100.0);
        QCOMPARE(early.speedAt(5'000'000'000LL), 1.0);
    }

    void aMoveNeedsFromAndTo()
    {
        QVERIFY(!DelayMove::fromJson(QJsonObject{{"toMs", 10}, {"atHostNs", "1"}}));
        QVERIFY(!DelayMove::fromJson(QJsonObject{{"fromMs", 0}, {"atHostNs", "1"}}));
        QVERIFY(!DelayMove::fromJson(QJsonObject{{"fromMs", 0}, {"toMs", 10}}));
        auto fallback = DelayMove::fromJson(QJsonObject{{"fromMs", 0}, {"toMs", 10}, {"atHostNs", "1"}, {"ratePct", -2}});
        QVERIFY(fallback);
        QCOMPARE(fallback->ratePct(), 3.0);
    }
    // --- SyncTunables ---

    void garbageIsDefaulted()
    {
        QJsonObject m{{"glideRatePct", "fast"}, {"aheadMs", QJsonValue()}, {"jumpMs", 2.5}, {"joinTimeoutS", 0.0},
                      {"reportWindowS", 99999.0}};
        SyncTunables t = SyncTunables::fromJson(m);
        SyncTunables d = SyncTunables::defaults();
        QCOMPARE(t.glideRatePct, d.glideRatePct);
        QCOMPARE(t.aheadMs, d.aheadMs);
        QCOMPARE(t.jumpMs, d.jumpMs);
        QCOMPARE(t.joinTimeoutS, d.joinTimeoutS);
        QCOMPARE(t.reportWindowS, d.reportWindowS);
        QCOMPARE(SyncTunables::fromJson(QJsonObject()).glideRatePct, 3.0);
        QCOMPARE(d.aheadMs, 60);
        QCOMPARE(d.jumpMs, 20);
        QCOMPARE(d.joinTimeoutS, 30);
        QCOMPARE(d.reportWindowS, 30);
    }

    void theNudgeLimitIsTheHosts()
    {
        QCOMPARE(SyncTunables::defaults().nudgeMaxFrames, 4);
        QCOMPARE(SyncTunables::fromJson(QJsonObject{{"nudgeMaxFrames", 1.0}}).nudgeMaxFrames, 1);
        QCOMPARE(SyncTunables::fromJson(QJsonObject{{"nudgeMaxFrames", 8.0}}).nudgeMaxFrames, 8);
        QCOMPARE(SyncTunables::fromJson(QJsonObject{{"nudgeMaxFrames", 0.0}}).nudgeMaxFrames, 1);
        QCOMPARE(SyncTunables::fromJson(QJsonObject{{"nudgeMaxFrames", 99.0}}).nudgeMaxFrames, 16);
        QCOMPARE(SyncTunables::fromJson(QJsonObject{{"nudgeMaxFrames", "many"}}).nudgeMaxFrames, 4);
    }

    void delayCapIs1500()
    {
        QJsonObject m{{"aheadMs", 9000.0}, {"jumpMs", -5.0}, {"glideRatePct", 7.0}, {"joinTimeoutS", 12.0}};
        SyncTunables t = SyncTunables::fromJson(m);
        QCOMPARE(t.aheadMs, 1500);
        QCOMPARE(t.jumpMs, 0);
        QCOMPARE(t.glideRatePct, 3.0);
        QCOMPARE(t.joinTimeoutS, 12);
        m["glideRatePct"] = 1.5;
        QCOMPARE(SyncTunables::fromJson(m).glideRatePct, 1.5);
    }

    void theReportWindowIsCappedAt120sOnTheTv()
    {
        QJsonObject m{{"reportWindowS", 3600.0}};
        QCOMPARE(SyncTunables::fromJson(m).reportWindowS, 120);
        m["reportWindowS"] = 90.0;
        QCOMPARE(SyncTunables::fromJson(m).reportWindowS, 90);
        // joinTimeoutS keeps its own range.
        m["joinTimeoutS"] = 600.0;
        QCOMPARE(SyncTunables::fromJson(m).joinTimeoutS, 600);
    }

    void joinConcealMarginIsRead()
    {
        // The player's own (no host sends it yet): 0..200 ms, 30 by default.
        QCOMPARE(SyncTunables::defaults().joinConcealMarginMs, 30);
        QCOMPARE(SyncTunables::fromJson(QJsonObject()).joinConcealMarginMs, 30);
        QJsonObject m{{"joinConcealMarginMs", 45.0}};
        QCOMPARE(SyncTunables::fromJson(m).joinConcealMarginMs, 45);
        m["joinConcealMarginMs"] = 900.0;
        QCOMPARE(SyncTunables::fromJson(m).joinConcealMarginMs, 200);
        m["joinConcealMarginMs"] = -1.0;
        QCOMPARE(SyncTunables::fromJson(m).joinConcealMarginMs, 0);
        m["joinConcealMarginMs"] = "late";
        QCOMPARE(SyncTunables::fromJson(m).joinConcealMarginMs, 30);
    }

    void theStreamTunablesDefaultAndClamp()
    {
        SyncTunables d = SyncTunables::defaults();
        QCOMPARE(d.driftMaxPpm, 300);
        QCOMPARE(d.nackMarginMs, 20);
        QJsonObject m{{"driftMaxPpm", 5000.0}, {"nackMarginMs", 1.0}};
        SyncTunables t = SyncTunables::fromJson(m);
        QCOMPARE(t.driftMaxPpm, 1000);
        QCOMPARE(t.nackMarginMs, 5);
        m["driftMaxPpm"] = -3.0;
        m["nackMarginMs"] = 900.0;
        t = SyncTunables::fromJson(m);
        QCOMPARE(t.driftMaxPpm, 0);
        QCOMPARE(t.nackMarginMs, 200);
        m["driftMaxPpm"] = "120";
        m["nackMarginMs"] = 35.0;
        t = SyncTunables::fromJson(m);
        QCOMPARE(t.driftMaxPpm, 120);
        QCOMPARE(t.nackMarginMs, 35);
        m["driftMaxPpm"] = "lots";
        m["nackMarginMs"] = 12.5;
        t = SyncTunables::fromJson(m);
        QCOMPARE(t.driftMaxPpm, 300);
        QCOMPARE(t.nackMarginMs, 20);
        // A host from before them sends neither.
        QCOMPARE(SyncTunables::fromJson(QJsonObject()).driftMaxPpm, 300);
        QCOMPARE(SyncTunables::fromJson(QJsonObject()).nackMarginMs, 20);
    }

    void theConcealGuardDefaultsTo10AndClamps()
    {
        QCOMPARE(SyncTunables::defaults().concealGuardMs, 10);
        QJsonObject m;
        QCOMPARE(SyncTunables::fromJson(m).concealGuardMs, 10);
        m["concealGuardMs"] = 25.0;
        QCOMPARE(SyncTunables::fromJson(m).concealGuardMs, 25);
        m["concealGuardMs"] = 0.0;
        QCOMPARE(SyncTunables::fromJson(m).concealGuardMs, 0);
        m["concealGuardMs"] = 400.0;
        QCOMPARE(SyncTunables::fromJson(m).concealGuardMs, 50);
        m["concealGuardMs"] = -4.0;
        QCOMPARE(SyncTunables::fromJson(m).concealGuardMs, 0);
        m["concealGuardMs"] = "soon";
        QCOMPARE(SyncTunables::fromJson(m).concealGuardMs, 10);
        m["concealGuardMs"] = 7.5;
        QCOMPARE(SyncTunables::fromJson(m).concealGuardMs, 10);
    }

    void passthroughTunablesAreRead()
    {
        for (const SyncTunables& d : {SyncTunables::defaults(), SyncTunables::fromJson(QJsonObject())}) {
            QCOMPARE(d.ptClock, 0);
            QCOMPARE(d.ptWrap, 0);
            QCOMPARE(d.ptWindowS, 120);
            QCOMPARE(d.ptLatencyMs, 0);
        }
        QJsonObject m{{"ptClock", 2.0}, {"ptWrap", "1"}, {"ptWindowS", 300.0}, {"ptLatencyMs", -120.0}};
        SyncTunables t = SyncTunables::fromJson(m);
        QCOMPARE(t.ptClock, 2);
        QCOMPARE(t.ptWrap, 1);
        QCOMPARE(t.ptWindowS, 300);
        QCOMPARE(t.ptLatencyMs, -120);
        m = QJsonObject{{"ptClock", 7.0}, {"ptWrap", -1.0}, {"ptWindowS", 5.0}, {"ptLatencyMs", 900.0}};
        t = SyncTunables::fromJson(m);
        QCOMPARE(t.ptClock, 2);
        QCOMPARE(t.ptWrap, 0);
        QCOMPARE(t.ptWindowS, 30);
        QCOMPARE(t.ptLatencyMs, 500);
        m["ptWindowS"] = 4000.0;
        m["ptLatencyMs"] = -900.0;
        t = SyncTunables::fromJson(m);
        QCOMPARE(t.ptWindowS, 600);
        QCOMPARE(t.ptLatencyMs, -500);
        m = QJsonObject{{"ptClock", "ts"}, {"ptWrap", 1.5}, {"ptWindowS", QJsonValue()}, {"ptLatencyMs", qQNaN()}};
        t = SyncTunables::fromJson(m);
        QCOMPARE(t.ptClock, 0);
        QCOMPARE(t.ptWrap, 0);
        QCOMPARE(t.ptWindowS, 120);
        QCOMPARE(t.ptLatencyMs, 0);
        // The report window's TV cap does not touch ptWindowS.
        m["ptWindowS"] = 600.0;
        QCOMPARE(SyncTunables::fromJson(m).ptWindowS, 600);
    }

    void stage4TunablesAreRead()
    {
        for (const SyncTunables& d : {SyncTunables::defaults(), SyncTunables::fromJson(QJsonObject())}) {
            QCOMPARE(d.ptQueueMs, 150);
            QCOMPARE(d.ptWarnKbps, 12000);
            QCOMPARE(d.ptWarnLossPct, 2);
            QCOMPARE(d.ptConceal, 0);
        }
        QJsonObject m{{"ptQueueMs", 300.0}, {"ptWarnKbps", "20000"}, {"ptWarnLossPct", 5.0}, {"ptConceal", 1.0}};
        SyncTunables t = SyncTunables::fromJson(m);
        QCOMPARE(t.ptQueueMs, 300);
        QCOMPARE(t.ptWarnKbps, 20000);
        QCOMPARE(t.ptWarnLossPct, 5);
        QCOMPARE(t.ptConceal, 1);
        m = QJsonObject{{"ptQueueMs", 10.0}, {"ptWarnKbps", 10.0}, {"ptWarnLossPct", -3.0}, {"ptConceal", -1.0}};
        t = SyncTunables::fromJson(m);
        QCOMPARE(t.ptQueueMs, 40);
        QCOMPARE(t.ptWarnKbps, 1000);
        QCOMPARE(t.ptWarnLossPct, 0);
        QCOMPARE(t.ptConceal, 0);
        m = QJsonObject{{"ptQueueMs", 5000.0}, {"ptWarnKbps", 90000.0}, {"ptWarnLossPct", 80.0}, {"ptConceal", 4.0}};
        t = SyncTunables::fromJson(m);
        QCOMPARE(t.ptQueueMs, 1000);
        QCOMPARE(t.ptWarnKbps, 50000);
        QCOMPARE(t.ptWarnLossPct, 50);
        QCOMPARE(t.ptConceal, 1);
        m = QJsonObject{{"ptQueueMs", "soon"}, {"ptWarnKbps", 1.5}, {"ptWarnLossPct", QJsonValue()}, {"ptConceal", qQNaN()}};
        t = SyncTunables::fromJson(m);
        QCOMPARE(t.ptQueueMs, 150);
        QCOMPARE(t.ptWarnKbps, 12000);
        QCOMPARE(t.ptWarnLossPct, 2);
        QCOMPARE(t.ptConceal, 0);
        QCOMPARE(t.ptWindowS, 120);
    }

    void theLimitsMatchTheHost()
    {
        QCOMPARE(SyncTunables::kMaxGlideRatePct, 3.0);
        QCOMPARE(SyncTunables::kMaxDelayMs, 1500);
        QCOMPARE(SyncTunables::kMaxReportWindowS, 120);
    }
    // --- GlidePlan ---

    void followsTheMove()
    {
        DelayMove moves[] = {DelayMove(150, 320, T, 3.0), DelayMove(320, 150, T, 3.0), DelayMove(200, 260, T, 2.0),
                             DelayMove::hold(300)};
        qint64 at[] = {0, T - 1, T, T + 1 * S, T + 2'500'000'000LL, T + 6 * S, T + 60 * S};
        int checked = 0;
        for (const DelayMove& move : moves) {
            for (qint64 ns : at) {
                QString where = QString("%1->%2 @%3").arg(move.fromMs()).arg(move.toMs()).arg(ns);
                qint64 line = jround(move.delayAtMs(ns) * MS);
                // No floor yet, or a floor below the whole line: exactly the move.
                for (qint64 floor : {qint64(-1), 100 * MS}) {
                    QCOMPARE(GlidePlan::delayNsFor(none, move, ns, floor), line);
                    QCOMPARE(GlidePlan::speedFor(none, move, ns, floor), move.speedAt(ns));
                    QVERIFY2(!GlidePlan::atFloor(none, move, ns, floor), qPrintable(where));
                }
                QCOMPARE(GlidePlan::lineNs(none, move, ns), line);
                QCOMPARE(GlidePlan::speedFor(move, ns), move.speedAt(ns));
                checked++;
            }
        }
        QCOMPARE(checked, 28);
        // A few points by hand: 150 -> 320 at 3 % rises 1/0.97 - 1 ms a ms.
        const DelayMove& up = moves[0];
        QCOMPARE(GlidePlan::delayNsFor(none, up, T, -1), 150 * MS);
        NEAR("up", 150 * MS + jround(1000 * MS * RISE), GlidePlan::delayNsFor(none, up, T + 1000 * MS, -1), 1);
        QCOMPARE(GlidePlan::delayNsFor(none, up, up.endHostNs(), -1), 320 * MS);
        NEAR("up", 0.97, GlidePlan::speedFor(up, T + 1000 * MS), 1e-12);
        NEAR("down", 1.03, GlidePlan::speedFor(moves[1], T + 1000 * MS), 1e-12);
    }

    void aTvSitsAtItsFloorUntilTheLineRisesPastIt()
    {
        DelayMove move(0, 320, T, 3.0);
        qint64 floor = 190 * MS;
        // At its own delay, at 1x, while the line is below it.
        qint64 crosses = T + jround(190 * MS / RISE);
        for (qint64 ns : {T - 1 * S, T, T + 1000 * MS, crosses - 1000 * MS}) {
            QCOMPARE(GlidePlan::delayNsFor(none, move, ns, floor), floor);
            QCOMPARE(GlidePlan::speedFor(none, move, ns, floor), 1.0);
            QVERIFY(GlidePlan::atFloor(none, move, ns, floor));
        }
        // Then on the line, at its speed, continuously.
        NEAR("crosses", floor, GlidePlan::delayNsFor(none, move, crosses, floor), 1);
        qint64 after = crosses + 1000 * MS;
        QCOMPARE(GlidePlan::delayNsFor(none, move, after, floor), jround(move.delayAtMs(after) * MS));
        NEAR("after", 0.97, GlidePlan::speedFor(none, move, after, floor), 1e-12);
        QVERIFY(!GlidePlan::atFloor(none, move, after, floor));
        // Ending at 320 with every other player, at the move's end.
        QCOMPARE(GlidePlan::delayNsFor(none, move, move.endHostNs(), floor), 320 * MS);
        NEAR("end", 0.97, GlidePlan::speedFor(none, move, move.endHostNs() - 1, floor), 1e-12);
        QCOMPARE(GlidePlan::speedFor(none, move, move.endHostNs(), floor), 1.0);
        // A player that cannot make D sits at its floor: heard late, at 1x.
        QCOMPARE(GlidePlan::delayNsFor(none, move, move.endHostNs() + 1, 400 * MS), 400 * MS);
        QCOMPARE(GlidePlan::speedFor(none, move, move.endHostNs() + 1, 400 * MS), 1.0);
    }

    void aMoveToZeroFollowsTheLineDownToItsFloor()
    {
        DelayMove move(320, 0, T, 3.0);
        qint64 floor = 190 * MS;
        QCOMPARE(GlidePlan::delayNsFor(none, move, T, floor), 320 * MS);
        qint64 during = T + 1000 * MS;
        QCOMPARE(GlidePlan::delayNsFor(none, move, during, floor), jround(move.delayAtMs(during) * MS));
        NEAR("during", 1.03, GlidePlan::speedFor(none, move, during, floor), 1e-12);
        qint64 reaches = T + jround(130 * MS / FALL);
        NEAR("reaches", floor, GlidePlan::delayNsFor(none, move, reaches, floor), 1);
        // Then at its floor (as soon as it can), at 1x, though the line goes on down.
        qint64 later = reaches + 1000 * MS;
        QVERIFY(move.gliding(later));
        QCOMPARE(GlidePlan::delayNsFor(none, move, later, floor), floor);
        QCOMPARE(GlidePlan::speedFor(none, move, later, floor), 1.0);
        QVERIFY(GlidePlan::atFloor(none, move, later, floor));
        QVERIFY(GlidePlan::atFloor(none, move, move.endHostNs() + 1, floor));
        QCOMPARE(GlidePlan::delayNsFor(none, DelayMove::hold(0), T, 0), 0LL);
    }

    // --- GlidePlan: eases and the picture's target (Android 0.9.5-rc2..rc4) ---

    void aloneThePictureWaitsForItsSound()
    {
        DelayMove alone(0, 0, 0, 3.0);
        qint64 lip = 480 * MS;
        GlidePlan asSoon(none, alone, 330 * MS, false);
        QCOMPARE(GlidePlan::aloneDelayNs(&asSoon, lip), lip);
        GlidePlan atD(none, DelayMove(0, 483, T, 3.0), 330 * MS, true);
        QCOMPARE(GlidePlan::aloneDelayNs(&atD, lip), 0LL);
        GlidePlan held(none, DelayMove::hold(300), -1, true);
        QCOMPARE(GlidePlan::aloneDelayNs(&held, lip), 0LL);
        QCOMPARE(GlidePlan::aloneDelayNs(nullptr, lip), 0LL);
        GlidePlan unmeasured(none, alone, -1, false);
        QCOMPARE(GlidePlan::aloneDelayNs(&unmeasured, 0), 0LL);
        QCOMPARE(GlidePlan::aloneDelayNs(&unmeasured, -5 * MS), 0LL);
    }

    void noEaseFromFurtherThanTwoSecondsOff()
    {
        QVERIFY(!GlidePlan::easeOnto(2'600 * MS, 483 * MS, T, 20 * MS, 3.0));
        QVERIFY(!GlidePlan::easeOnto(0, 2'100 * MS, T, 20 * MS, 3.0));
        QCOMPARE(GlidePlan::easeOnto(1 * MS, 2'000 * MS, T, 20 * MS, 3.0)->fromMs(), -1999);
    }

    void aTvComingToDEasesOntoTheLine()
    {
        qint64 jump = 20 * MS;
        // Heard at 300 ms, the line at 483 ms: 183 ms below it, slowed onto it.
        std::optional<DelayMove> ease = GlidePlan::easeOnto(300 * MS, 483 * MS, T, jump, 3.0);
        QVERIFY(ease);
        QCOMPARE(ease->fromMs(), -183);
        QCOMPARE(ease->toMs(), 0);
        GlidePlan plan(none, DelayMove::hold(483), 250 * MS, true, ease);
        QCOMPARE(plan.delayNs(T), 300 * MS);
        NEAR("slowed", 0.97, plan.speed(T + MS), 1e-9);
        qint64 end = ease->endHostNs();
        NEAR("length", 5'917'000'000LL, end - T, 1'000'000);
        QVERIFY(!plan.easedIn(end - 1));
        QVERIFY(plan.easedIn(end));
        QCOMPARE(plan.delayNs(end), 483 * MS);
        QCOMPARE(plan.speed(end), 1.0);
        NEAR("halfway", 391.5 * MS, plan.delayNs(T + (end - T) / 2), MS);
        QVERIFY(!GlidePlan::easeOnto(470 * MS, 483 * MS, T, jump, 3.0));
        std::optional<DelayMove> down = GlidePlan::easeOnto(600 * MS, 483 * MS, T, jump, 3.0);
        QCOMPARE(down->fromMs(), 117);
        NEAR("sped up", 1.03, GlidePlan(none, DelayMove::hold(483), -1, true, down).speed(T + MS), 1e-9);
        GlidePlan noEase(none, DelayMove::hold(483), -1, true);
        QVERIFY(noEase.easedIn(T));
        QCOMPARE(noEase.easeNs(T), 0LL);
    }

    // --- Android 0.9.5-rc5: the start noise ---

    void anEaseOntoDNeverStartsUnderWhatTheWriterCanPlay()
    {
        const qint64 ms = 1'000'000LL;
        // The 11:25 rejoin on .105: heard 255 ms as soon as it can, its floor at D about 290 ms.
        QCOMPARE(GlidePlan::easeStartNs(255 * ms, 10 * ms, 290 * ms), 290 * ms);
        // Above the floor: where it is heard, plus what the stretch holds once it starts.
        QCOMPARE(GlidePlan::easeStartNs(400 * ms, 10 * ms, 290 * ms), 410 * ms);
        // No floor known: heard plus the hold; nothing heard: none.
        QCOMPARE(GlidePlan::easeStartNs(255 * ms, 10 * ms, -1), 265 * ms);
        QCOMPARE(GlidePlan::easeStartNs(-1, 10 * ms, 290 * ms), qint64(-1));
        // A start (heard at its floor): within jumpNs, so still no ease.
        QVERIFY(!GlidePlan::easeOnto(GlidePlan::easeStartNs(290 * ms, 10 * ms, 290 * ms), 290 * ms, T, 20 * ms, 3.0));
    }

    static qint64 whenLineAt(const DelayMove& move, qint64 ns)
    {
        qint64 t = T;
        while (GlidePlan::lineNs(std::nullopt, move, t) < ns) {
            t += 1'000'000LL;
        }
        return t;
    }

    void settlesWhileItSitsAtItsFloorUnderTheLine()
    {
        const qint64 ms = 1'000'000LL;
        // A start: the line rises 0 -> 429 ms from T while this player's floor is 250 ms.
        DelayMove start(0, 429, T, 3.0);
        const qint64 floor = 250 * ms;
        GlidePlan plan(std::nullopt, start, floor, true);
        QVERIFY(plan.settling(T));
        QVERIFY(plan.settling(T + 5'000 * ms)); // the line at about 150 ms, still under 250
        QVERIFY(!plan.settling(start.endHostNs() + 1)); // on the line at 429 ms, well above its floor
        // Just past its floor: settling until the line is kSettleAboveFloorNs over it.
        QVERIFY(plan.settling(whenLineAt(start, 300 * ms)));
        QVERIFY(!plan.settling(whenLineAt(start, 400 * ms)));
        // A D that never gets that far over its floor keeps settling at D.
        DelayMove high(0, 535, T, 3.0);
        GlidePlan close(std::nullopt, high, 508 * ms, true);
        QVERIFY(close.settling(high.endHostNs() + 1));
        // Easing onto the line, above its floor: settling too (rc4).
        GlidePlan easing(std::nullopt, start, floor, true, DelayMove(-40, 0, start.endHostNs(), 3.0));
        QVERIFY(easing.settling(start.endHostNs() + 1));
        // No floor known: never at it.
        QVERIFY(!GlidePlan(std::nullopt, start, -1, true).settling(start.endHostNs() + 1));
    }

    void anEaseAndAGlideAddTheirSlopesWithinTheStretchsThreePercent()
    {
        DelayMove rise(150, 320, T, 3.0);
        DelayMove ease(-100, 0, T, 3.0);
        GlidePlan plan(none, rise, -1, true, ease);
        // Both rising, the line at the full rate: the ease waits, so 0.97, never 0.94.
        NEAR("both rising", 0.97, plan.speed(T + MS), 1e-12);
        qint64 lineEnd = rise.endHostNs();
        QCOMPARE(plan.easeNs(lineEnd - MS), -100 * MS);
        QVERIFY(!plan.easedIn(lineEnd));
        NEAR("then it runs", 0.97, plan.speed(lineEnd + MS), 1e-12);
        qint64 easeLength = ease.endHostNs() - T;
        QVERIFY(!plan.easedIn(lineEnd + easeLength - MS));
        QVERIFY(plan.easedIn(lineEnd + easeLength + 1));
        QCOMPARE(plan.delayNs(lineEnd + easeLength + 1), 320 * MS);
        QCOMPARE(plan.speed(lineEnd + easeLength + 1), 1.0);
        DelayMove fall(320, 150, T, 3.0);
        NEAR("opposite", 1.0 / (1 / 1.03 + 1 / 0.97 - 1),
             GlidePlan(none, fall, -1, true, DelayMove(-100, 0, T, 3.0)).speed(T + MS), 1e-12);
        NEAR("both falling", 1.03, GlidePlan(none, fall, -1, true, DelayMove(100, 0, T, 3.0)).speed(T + MS), 1e-12);
        DelayMove slowRise(150, 320, T, 2.0);
        GlidePlan shared(none, slowRise, -1, true, ease);
        NEAR("shared", 0.97, shared.speed(T + MS), 1e-12);
        double share = (RISE - (1 / 0.98 - 1)) / RISE;
        NEAR("share", -100 * MS + jround(share * RISE * 1'000'000'000.0), shared.easeNs(T + 1'000'000'000LL), 2);
        QVERIFY(!GlidePlan(none, rise, -1, true).ease);
    }

    void aPlansDelayMovesAsItsSpeedSaysAndNeverPastThreePercent()
    {
        std::vector<GlidePlan> plans = {
            GlidePlan(none, DelayMove(150, 320, T, 3.0), -1, true, DelayMove(-100, 0, T, 3.0)),
            GlidePlan(none, DelayMove(320, 150, T, 3.0), -1, true, DelayMove(100, 0, T, 3.0)),
            GlidePlan(none, DelayMove(150, 320, T, 2.0), -1, true, DelayMove(-60, 0, T, 3.0)),
            GlidePlan(DelayMove(0, 200, T - 10'000'000'000LL, 3.0), DelayMove(200, 480, T + 3'000'000'000LL, 3.0),
                      120 * MS, true, DelayMove(-90, 0, T, 3.0)),
            GlidePlan(none, DelayMove(480, 0, T, 3.0), 300 * MS, true, DelayMove(50, 0, T, 3.0)),
        };
        qint64 step = 10 * MS;
        for (const GlidePlan& plan : plans) {
            for (qint64 t = T - 1'000'000'000LL; t < T + 30'000'000'000LL; t += step) {
                double speed = plan.speed(t);
                QVERIFY2(speed >= 0.97 - 1e-12 && speed <= 1.03 + 1e-12, qPrintable(QString::number(speed)));
                qint64 moved = plan.delayNs(t + step) - plan.delayNs(t);
                QVERIFY2(moved <= jround(RISE * step) + 2 && moved >= -jround(FALL * step) - 2,
                         qPrintable(QString::number(moved)));
            }
        }
    }

    void anEaseRunsOnceTheLineSitsAtTheFloor()
    {
        DelayMove down(480, 0, T, 3.0);
        DelayMove ease(50, 0, T, 3.0);
        GlidePlan plan(none, down, 300 * MS, true, ease);
        qint64 floorAt = T + jround(180 / FALL * MS);
        QCOMPARE(plan.easeNs(floorAt - MS), 50 * MS);
        qint64 easeLength = ease.endHostNs() - T;
        QVERIFY(!plan.easedIn(floorAt + easeLength - 2 * MS));
        QVERIFY(plan.easedIn(floorAt + easeLength + 2 * MS));
        QCOMPARE(plan.delayNs(floorAt + easeLength + 2 * MS), 300 * MS);
        NEAR("at the floor", 1.03, plan.speed(floorAt + MS), 1e-12);
    }

    void aTvSwitchedBackOnMidSoloGlideEasesOntoTheGroupNotJumps()
    {
        DelayMove solo(480, 0, T, 3.0);
        GlidePlan followed(none, solo, 150 * MS, true);
        qint64 t = T + 6'000'000'000LL;
        qint64 heard = followed.delayNs(t);
        NEAR("heard", 305.2 * MS, heard, 0.1 * MS);
        DelayMove resync(480, 480, t, 3.0);
        std::optional<DelayMove> ease = GlidePlan::easeAfter(&followed, none, resync, 150 * MS, t, 3.0);
        QCOMPARE(ease->fromMs(), -175);
        GlidePlan plan(none, resync, 150 * MS, true, ease);
        NEAR("no jump", heard, plan.delayNs(t), MS / 2);
        NEAR("slowed", 0.97, plan.speed(t + MS), 1e-12);
        QVERIFY(plan.easedIn(ease->endHostNs()));
        QCOMPARE(plan.delayNs(ease->endHostNs()), 480 * MS);
        DelayMove group = DelayMove::hold(480);
        std::optional<DelayMove> older = GlidePlan::easeAfter(&followed, none, group, 150 * MS, t, 3.0);
        NEAR("older host", heard, GlidePlan(none, group, 150 * MS, true, older).delayNs(t), MS / 2);
    }

    void aTvLeavingWhileEasingKeepsItsEaseOnce()
    {
        DelayMove group = DelayMove::hold(480);
        DelayMove ease(-330, 0, T, 3.0);
        GlidePlan followed(none, group, 150 * MS, true, ease);
        qint64 t = T + 3'000'000'000LL;
        qint64 heard = followed.delayNs(t);
        DelayMove solo(int(jround(heard / 1e6)), 0, t, 3.0);
        std::optional<DelayMove> after = GlidePlan::easeAfter(&followed, none, solo, 150 * MS, t, 3.0);
        QVERIFY(!after);
        GlidePlan plan(none, solo, 150 * MS, true, after);
        NEAR("no jump", heard, plan.delayNs(t), MS / 2);
        NEAR("one slope", 1.03, plan.speed(t + MS), 1e-12);
    }

    void theSameLineKeepsItsEaseAndAContinuousNewMoveCarriesItOn()
    {
        DelayMove group = DelayMove::hold(483);
        DelayMove ease(-183, 0, T, 3.0);
        GlidePlan followed(none, group, 250 * MS, true, ease);
        qint64 t = T + 2'000'000'000LL;
        QVERIFY(GlidePlan::easeAfter(&followed, none, DelayMove::hold(483), 250 * MS, t, 3.0) == ease);
        QVERIFY(!GlidePlan::easeAfter(nullptr, none, group, 250 * MS, t, 3.0));
        DelayMove up(483, 600, T + 4'000'000'000LL, 3.0);
        std::optional<DelayMove> carried = GlidePlan::easeAfter(&followed, group, up, 250 * MS, t, 3.0);
        GlidePlan plan(group, up, 250 * MS, true, carried);
        NEAR("now", followed.delayNs(t), plan.delayNs(t), MS / 2);
        NEAR("later", followed.delayNs(t + 1'000'000'000LL), plan.delayNs(t + 1'000'000'000LL), MS);
    }

    void atDThePictureFollowsThePlanWhateverTheTarget()
    {
        GlidePlan atD(none, DelayMove::hold(483), 330 * MS, true);
        qint64 line = atD.delayNs(T);
        QCOMPARE(line, 483 * MS);
        QCOMPARE(GlidePlan::pictureTargetNs(&atD, T, std::nullopt, 400 * MS, 0), line);
        QCOMPARE(GlidePlan::pictureTargetNs(&atD, T, target(200, true), 400 * MS, 400 * MS), line);
        QCOMPARE(GlidePlan::pictureTargetNs(&atD, T, target(0, false), 400 * MS, 0), line);
        QCOMPARE(GlidePlan::pictureTargetNs(&atD, T, target(500, false), 0, 0), line);
    }

    void lipSyncTargetUsesTheTvsOwnSoundDelay()
    {
        GlidePlan alone(none, DelayMove::hold(0), 330 * MS, false);
        QCOMPARE(GlidePlan::pictureTargetNs(&alone, T, target(380, true), 410 * MS, 0), 410 * MS);
        QCOMPARE(GlidePlan::pictureTargetNs(nullptr, T, target(380, true), 410 * MS, 0), 410 * MS);
        QCOMPARE(GlidePlan::pictureTargetNs(&alone, T, target(380, true), 0, 0), 380 * MS);
        QCOMPARE(GlidePlan::pictureTargetNs(&alone, T, target(380, true), -1, 0), 380 * MS);
        QCOMPARE(GlidePlan::pictureTargetNs(&alone, T, target(0, true), 0, 0), 0LL);
        QCOMPARE(GlidePlan::pictureTargetNs(&alone, T, target(std::nullopt, true), 0, 0), 0LL);
        QCOMPARE(GlidePlan::pictureTargetNs(&alone, T, target(std::nullopt, true), 410 * MS, 0), 410 * MS);
    }

    void noLipSyncTargetZeroOrUnknownShowsAsSoonAsItCan()
    {
        GlidePlan alone(none, DelayMove::hold(0), 330 * MS, false);
        QCOMPARE(GlidePlan::pictureTargetNs(&alone, T, target(0, false), 410 * MS, 410 * MS), 0LL);
        QCOMPARE(GlidePlan::pictureTargetNs(&alone, T, target(std::nullopt, false), 410 * MS, 410 * MS), 0LL);
        QCOMPARE(GlidePlan::pictureTargetNs(&alone, T, target(0, std::nullopt), 410 * MS, 410 * MS), 0LL);
        QCOMPARE(GlidePlan::pictureTargetNs(nullptr, T, target(std::nullopt, std::nullopt), 410 * MS, 410 * MS), 0LL);
    }

    void groupedTargetNotYetAtDFollowsTheTvsOwnSound()
    {
        DelayMove up(0, 483, T, 3.0);
        GlidePlan notYet(none, up, 330 * MS, false);
        qint64 at = T + 2'000'000'000LL;
        QCOMPARE(GlidePlan::pictureTargetNs(&notYet, at, target(483, false), 410 * MS, 0), 410 * MS);
        QCOMPARE(GlidePlan::pictureTargetNs(&notYet, at, target(483, std::nullopt), 0, 0), 330 * MS);
        GlidePlan unmeasured(none, DelayMove::hold(483), -1, false);
        QCOMPARE(GlidePlan::pictureTargetNs(&unmeasured, at, target(483, false), 0, 0), 0LL);
        QCOMPARE(GlidePlan::pictureTargetNs(nullptr, at, target(483, false), 0, 0), 0LL);
        QCOMPARE(GlidePlan::pictureTargetNs(nullptr, at, target(483, false), 410 * MS, 0), 410 * MS);
    }

    void noTargetKeepsTheOlderHostsRules()
    {
        qint64 lip = 480 * MS;
        GlidePlan alone(none, DelayMove::hold(0), 330 * MS, false);
        QCOMPARE(GlidePlan::pictureTargetNs(&alone, T, std::nullopt, 999 * MS, lip), lip);
        QCOMPARE(GlidePlan::pictureTargetNs(&alone, T, std::nullopt, 999 * MS, 0), 0LL);
        QCOMPARE(GlidePlan::pictureTargetNs(nullptr, T, std::nullopt, 999 * MS, lip), 0LL);
    }

    // --- ModeSwitch, ModePlayhead (Android 0.9.5-rc6) ---

    void modeInstantFollowsTheMark()
    {
        ModeSwitch prev{true, 0, false};
        ModeSwitch mode{false, 1000, false};
        QVERIFY(!ModeSwitch::instantAt(prev, mode, 999));
        QVERIFY(ModeSwitch::instantAt(prev, mode, 1000));
        QVERIFY(ModeSwitch::instantAt(prev, mode, 5000));
        // Back to synced: instant before the mark, synced from it.
        ModeSwitch back{true, 2000, true};
        QVERIFY(ModeSwitch::instantAt(mode, back, 1999));
        QVERIFY(!ModeSwitch::instantAt(mode, back, 2000));
    }

    void noModeIsSynced()
    {
        QVERIFY(!ModeSwitch::instantAt(std::nullopt, std::nullopt, 1000));
        QVERIFY(!ModeSwitch::instantAt(ModeSwitch{false, 0, false}, std::nullopt, 1000));
        // No prev before the mark is synced.
        QVERIFY(!ModeSwitch::instantAt(std::nullopt, ModeSwitch{false, 1000, false}, 999));
    }

    void aMalformedModeIsNone()
    {
        QVERIFY(!ModeSwitch::fromJson(QJsonObject()));
        QVERIFY(!ModeSwitch::fromJson(QJsonObject{{"synced", "yes"}, {"atHostNs", 5.0}}));
        QVERIFY(!ModeSwitch::fromJson(QJsonObject{{"synced", true}, {"atHostNs", "x"}}));
        QVERIFY(!ModeSwitch::fromJson(QJsonObject{{"synced", true}, {"atHostNs", 5.5}}));
        QVERIFY(!ModeSwitch::fromJson(QJsonObject{{"synced", true}, {"atHostNs", 9007199254740992.0}}));
        QVERIFY(!ModeSwitch::fromJson(QJsonObject{{"synced", true}}));
        auto ok = ModeSwitch::fromJson(QJsonObject{{"synced", true}, {"atHostNs", " 123 "}});
        QVERIFY(ok);
        QCOMPARE(ok->atHostNs, qint64(123));
        QVERIFY(ok->synced);
        QVERIFY(!ok->jump);
        // The host's nanoseconds as a string: past 2^53, exactly.
        auto big = ModeSwitch::fromJson(QJsonObject{{"synced", false}, {"atHostNs", "9007199254740993"}});
        QVERIFY(big);
        QCOMPARE(big->atHostNs, qint64(9007199254740993LL));
    }

    void aModesJumpIsParsedAndPairsAreReadWhole()
    {
        QVERIFY(ModeSwitch::fromJson(QJsonObject{{"synced", true}, {"atHostNs", 10.0}, {"jump", true}})->jump);
        ModeSwitch::Pair pair{ModeSwitch{true, 0, false}, ModeSwitch{false, 1000, false}};
        QVERIFY(!ModeSwitch::instantAt(std::optional<ModeSwitch::Pair>(pair), 999));
        QVERIFY(ModeSwitch::instantAt(std::optional<ModeSwitch::Pair>(pair), 1000));
        QVERIFY(!ModeSwitch::instantAt(std::optional<ModeSwitch::Pair>(), 1000));
    }

    void withNoModeThePlayheadStays()
    {
        for (bool atD : {false, true}) {
            for (bool instant : {false, true}) {
                for (bool jump : {false, true}) {
                    QCOMPARE(ModePlayhead::next(false, atD, instant, jump), ModePlayhead::Action::Stay);
                }
            }
        }
    }

    void atDAnInstantHeadCuts()
    {
        QCOMPARE(ModePlayhead::next(true, true, true, false), ModePlayhead::Action::CutToInstant);
        QCOMPARE(ModePlayhead::next(true, true, true, true), ModePlayhead::Action::CutToInstant);
    }

    void asSoonASyncedHeadJumpsOrEasesOntoD()
    {
        QCOMPARE(ModePlayhead::next(true, false, false, true), ModePlayhead::Action::JumpOntoD);
        QCOMPARE(ModePlayhead::next(true, false, false, false), ModePlayhead::Action::EaseOntoD);
    }

    void whereTheHeadAlreadyIsItStays()
    {
        QCOMPARE(ModePlayhead::next(true, true, false, true), ModePlayhead::Action::Stay);
        QCOMPARE(ModePlayhead::next(true, true, false, false), ModePlayhead::Action::Stay);
        QCOMPARE(ModePlayhead::next(true, false, true, true), ModePlayhead::Action::Stay);
        QCOMPARE(ModePlayhead::next(true, false, true, false), ModePlayhead::Action::Stay);
    }

    void theJumpIsTheSwitchThatHoldsAtTheBlock()
    {
        ModeSwitch instant{false, 1000, true};
        ModeSwitch synced{true, 2000, true};
        std::optional<ModeSwitch::Pair> pair = ModeSwitch::Pair{instant, synced};
        QVERIFY(ModePlayhead::jumpAt(pair, 2000));
        QVERIFY(ModePlayhead::jumpAt(pair, 1999));
        std::optional<ModeSwitch::Pair> eased = ModeSwitch::Pair{instant, ModeSwitch{true, 2000, false}};
        QVERIFY(!ModePlayhead::jumpAt(eased, 2000));
        QVERIFY(ModePlayhead::jumpAt(eased, 1999));
        // No prev before the mark, no mode at all: no jump.
        QVERIFY(!ModePlayhead::jumpAt(ModeSwitch::Pair{std::nullopt, synced}, 1999));
        QVERIFY(!ModePlayhead::jumpAt(std::nullopt, 2000));
    }

    void atDTheNewestBlockDecidesElseTheHead()
    {
        QCOMPARE(ModePlayhead::decisionNs(true, 100, 900), qint64(900));
        QCOMPARE(ModePlayhead::decisionNs(false, 100, 900), qint64(100));
        // Nothing queued as soon as it can: the newest that came.
        QCOMPARE(ModePlayhead::decisionNs(false, ModeSwitch::kNone, 900), qint64(900));
        QCOMPARE(ModePlayhead::decisionNs(true, ModeSwitch::kNone, ModeSwitch::kNone), ModeSwitch::kNone);
    }

    void theCutGoesToTheInstantSwitchsMark()
    {
        ModeSwitch synced{true, 500, true};
        ModeSwitch instant{false, 1000, false};
        QCOMPARE(ModePlayhead::cutMarkNs(ModeSwitch::Pair{synced, instant}, 1200), qint64(1000));
        // Back to synced at 2000, read before it: prev's mark.
        QCOMPARE(ModePlayhead::cutMarkNs(ModeSwitch::Pair{instant, ModeSwitch{true, 2000, true}}, 1500), qint64(1000));
        QCOMPARE(ModePlayhead::cutMarkNs(ModeSwitch::Pair{std::nullopt, instant}, 900), ModeSwitch::kNone);
        QCOMPARE(ModePlayhead::cutMarkNs(std::nullopt, 900), ModeSwitch::kNone);
    }

    void onlyASwitchFromInstantJumps()
    {
        // As soon as it can on a synced head with no instant play before it: an ease.
        bool from = ModePlayhead::fromInstant(true, false, false, true, false);
        ModePlayhead::Action a = ModePlayhead::next(true, false, false, true);
        QVERIFY(!ModePlayhead::jumpEntry(a, from));
        // After instant turns, the synced head's jump goes onto D at once.
        from = ModePlayhead::fromInstant(true, false, true, false, false);
        from = ModePlayhead::fromInstant(true, from, true, false, false);
        QVERIFY(from);
        QVERIFY(ModePlayhead::jumpEntry(a, from));
        // Kept while it waits to come onto D, cleared once there.
        from = ModePlayhead::fromInstant(true, from, false, true, false);
        QVERIFY(from);
        QVERIFY(!ModePlayhead::fromInstant(true, from, false, true, true));
        // Heard synced as soon as it can with no D wanted, or the modes cleared: no jump later.
        QVERIFY(!ModePlayhead::fromInstant(true, true, false, false, false));
        QVERIFY(!ModePlayhead::fromInstant(false, true, true, true, false));
        // An ease never jumps.
        QVERIFY(!ModePlayhead::jumpEntry(ModePlayhead::Action::EaseOntoD, true));
    }

    // --- PictureGlide under the host's modes (Android 0.9.5-rc6) ---

    void pictureSetJumpsAtOnce()
    {
        const qint64 FRAME = 16'666'667LL;
        PictureGlide g;
        double rate = PictureGlide::rateFor(3.0);
        qint64 captured = 0;
        g.delayNs(0, captured, rate);
        g.delayNs(480 * MS, captured += FRAME, rate);
        // Onto D at once: the next frame is there, not a glide's step from it.
        g.set(480 * MS);
        QCOMPARE(g.appliedNs(), 480 * MS);
        QCOMPARE(g.delayNs(480 * MS, captured += 10 * FRAME, rate), 480 * MS);
        // From there it glides again as before.
        QCOMPARE(g.delayNs(0, captured += FRAME, rate), 480 * MS - jround(FRAME * rate));
        // To instant: 0 at once; never below.
        g.set(0);
        QCOMPARE(g.delayNs(0, captured += FRAME, rate), qint64(0));
        // The frame after a set counts no capture time before it: it starts there, not a step on.
        g.set(0);
        QCOMPARE(g.delayNs(480 * MS, captured += 3 * FRAME, rate), qint64(0));
        g.set(-5);
        QCOMPARE(g.appliedNs(), qint64(0));
    }

    void withNoModeEveryFrameGlidesAsToday()
    {
        QCOMPARE(PictureGlide::step(std::nullopt, 0, false), PictureGlide::Step::Glide);
        QCOMPARE(PictureGlide::step(std::nullopt, 0, true), PictureGlide::Step::Glide);
        QVERIFY(!PictureGlide::shownInstant(std::nullopt, PictureGlide::Step::Glide));
        QVERIFY(!PictureGlide::releaseQueued(std::nullopt, 0, 1000 * MS));
        QCOMPARE(PictureGlide::jumpTargetNs(nullptr, 0, 7), qint64(7));
    }

    void aFrameFollowsTheSwitchAtItsCaptureTime()
    {
        const auto instantThenSynced = [](bool jump) {
            return std::optional<ModeSwitch::Pair>(
                    ModeSwitch::Pair{ModeSwitch{false, 100 * MS, false}, ModeSwitch{true, 1000 * MS, jump}});
        };
        auto jump = instantThenSynced(true);
        QCOMPARE(PictureGlide::step(jump, 999 * MS, false), PictureGlide::Step::Instant);
        QVERIFY(PictureGlide::shownInstant(jump, PictureGlide::Step::Instant));
        // Synced after instant frames, the switch saying jump: onto D at once.
        QCOMPARE(PictureGlide::step(jump, 1000 * MS, true), PictureGlide::Step::Jump);
        QVERIFY(!PictureGlide::shownInstant(jump, PictureGlide::Step::Jump));
        // No instant frame shown since the last synced one (a join, a frame after the jump): a glide.
        QCOMPARE(PictureGlide::step(jump, 1000 * MS, false), PictureGlide::Step::Glide);
        // A switch that says ease: a glide.
        QCOMPARE(PictureGlide::step(instantThenSynced(false), 1000 * MS, true), PictureGlide::Step::Glide);
    }

    void aSwitchToInstantReleasesTheQueuedFrames()
    {
        std::optional<ModeSwitch::Pair> toInstant
                = ModeSwitch::Pair{ModeSwitch{true, 100 * MS, false}, ModeSwitch{false, 1000 * MS, false}};
        QVERIFY(PictureGlide::releaseQueued(toInstant, 900 * MS, 1000 * MS));
        QVERIFY(!PictureGlide::releaseQueued(toInstant, 800 * MS, 900 * MS));
        // The head instant already (due at once on its own), or a switch to synced: nothing to release.
        QVERIFY(!PictureGlide::releaseQueued(toInstant, 1000 * MS, 1100 * MS));
        std::optional<ModeSwitch::Pair> toSynced
                = ModeSwitch::Pair{ModeSwitch{false, 100 * MS, false}, ModeSwitch{true, 1000 * MS, true}};
        QVERIFY(!PictureGlide::releaseQueued(toSynced, 900 * MS, 1000 * MS));
    }

    void aPictureJumpGoesWhereTheSoundGoes()
    {
        DelayMove line(400, 400, 0, 3.0);
        // The sound at D: the plan's own target, its ease in it.
        GlidePlan atD(std::nullopt, line, 50 * MS, true, DelayMove(-100, 0, 0, 3.0));
        QCOMPARE(PictureGlide::jumpTargetNs(&atD, 1000 * MS, 7), atD.delayNs(1000 * MS));
        // Not at D yet: the floored line it jumps onto, not the as-soon target.
        GlidePlan asSoon(std::nullopt, line, 50 * MS, false);
        QCOMPARE(PictureGlide::jumpTargetNs(&asSoon, 1000 * MS, 7), 400 * MS);
        GlidePlan floored(std::nullopt, line, 500 * MS, false);
        QCOMPARE(PictureGlide::jumpTargetNs(&floored, 1000 * MS, 7), 500 * MS);
        // The sound's own ease is not where it jumps to: onto the line.
        GlidePlan easing(std::nullopt, line, 50 * MS, false, DelayMove(-100, 0, 0, 3.0));
        QCOMPARE(PictureGlide::jumpTargetNs(&easing, 1000 * MS, 7), 400 * MS);
    }

    void noPictureJumpWhenTheSoundCannotFollow()
    {
        DelayMove line(400, 400, 0, 3.0);
        GlidePlan atD(std::nullopt, line, 50 * MS, true);
        GlidePlan asSoon(std::nullopt, line, 50 * MS, false);
        // The sound on D's path, at D or about to jump onto it: the picture jumps with it.
        QVERIFY(PictureGlide::canJump(&atD, false));
        QVERIFY(PictureGlide::canJump(&asSoon, false));
        // No plan, a floor not measured (an untimed sound), or the sound passing through on
        // an output of its own: the picture glides.
        GlidePlan untimed(std::nullopt, line, -1, false);
        GlidePlan untimedAtD(std::nullopt, line, -1, true);
        QVERIFY(!PictureGlide::canJump(nullptr, false));
        QVERIFY(!PictureGlide::canJump(&untimed, false));
        QVERIFY(!PictureGlide::canJump(&untimedAtD, false));
        QVERIFY(!PictureGlide::canJump(&atD, true));
    }

    // --- PictureGlide ---

    void thePictureNeverJumpsToItsTarget()
    {
        const qint64 FRAME = 16'666'667LL;
        PictureGlide g;
        double rate = PictureGlide::rateFor(3.0);
        NEAR("rate", 0.045, rate, 1e-12);
        qint64 captured = 1'000'000'000LL;
        QCOMPARE(g.delayNs(480 * MS, captured, rate), 0LL);
        qint64 last = 0;
        int frames = 0;
        while (g.appliedNs() < 480 * MS) {
            captured += FRAME;
            qint64 d = g.delayNs(480 * MS, captured, rate);
            QVERIFY(d - last <= jround(FRAME * rate));
            QVERIFY(d >= last);
            last = d;
            frames++;
        }
        NEAR("frames", 640, frames, 2);
        captured += FRAME;
        QCOMPARE(g.delayNs(480 * MS, captured, rate), 480 * MS);
    }

    void lettingGoIsAGlideToo()
    {
        const qint64 FRAME = 16'666'667LL;
        PictureGlide g;
        double rate = PictureGlide::rateFor(3.0);
        qint64 captured = 0;
        g.delayNs(0, captured, rate);
        for (int i = 0; i < 2000; i++) {
            g.delayNs(300 * MS, captured += FRAME, rate);
        }
        QCOMPARE(g.appliedNs(), 300 * MS);
        qint64 d = g.delayNs(0, captured += FRAME, rate);
        QCOMPARE(d, 300 * MS - jround(FRAME * rate));
        for (int i = 0; i < 2000; i++) {
            d = g.delayNs(0, captured += FRAME, rate);
        }
        QCOMPARE(d, 0LL);
    }

    void aGapOrAStepBackDoesNotJumpIt()
    {
        const qint64 FRAME = 16'666'667LL;
        PictureGlide g;
        double rate = PictureGlide::rateFor(3.0);
        g.delayNs(0, 0, rate);
        QCOMPARE(g.delayNs(480 * MS, 10'000'000'000LL, rate), jround(PictureGlide::kMaxStepNs * rate));
        qint64 d = g.appliedNs();
        QCOMPARE(g.delayNs(480 * MS, 5'000'000'000LL, rate), d);
        QVERIFY(g.delayNs(-5, 5'000'000'000LL + FRAME, rate) < d);
    }

    void itsRateIsTheSoundsWithAMargin()
    {
        NEAR("2 %", 0.03, PictureGlide::rateFor(2.0), 1e-12);
        NEAR("clamped", 0.045, PictureGlide::rateFor(9.0), 1e-12);
        NEAR("zero", 0.045, PictureGlide::rateFor(0.0), 1e-12);
        NEAR("NaN", 0.045, PictureGlide::rateFor(std::nan("")), 1e-12);
    }

    void speedIsOneWhenHolding()
    {
        DelayMove hold = DelayMove::hold(300);
        DelayMove up(150, 320, T, 3.0);
        for (qint64 ns : {qint64(0), T - 1, T, T + 1 * S, T + 60 * S}) {
            QCOMPARE(GlidePlan::speedFor(hold, ns), 1.0);
            QCOMPARE(GlidePlan::speedFor(none, hold, ns, 190 * MS), 1.0);
            QCOMPARE(GlidePlan::speedFor(none, hold, ns, 400 * MS), 1.0);
        }
        QCOMPARE(GlidePlan::speedFor(up, T - 1), 1.0);
        QCOMPARE(GlidePlan::speedFor(up, up.endHostNs()), 1.0);
        QCOMPARE(GlidePlan::speedFor(up, up.endHostNs() + 1 * S), 1.0);
    }

    void dIsTheMoveInForceOfTwo()
    {
        // A glide out of unsynced, and a move announced while it was still under way.
        DelayMove prev(0, 320, T, 3.0);
        qint64 t2 = prev.endHostNs() + 1000 * MS;
        DelayMove move(320, 400, t2, 3.0);
        QVERIFY(prev.gliding(t2 - 2000 * MS));

        // Captured before the move: prev, gliding.
        qint64 during = T + 5000 * MS;
        QCOMPARE(GlidePlan::delayNsFor(prev, move, during, -1), jround(prev.delayAtMs(during) * MS));
        NEAR("during", 0.97, GlidePlan::speedFor(prev, move, during, -1), 1e-12);
        QCOMPARE(GlidePlan::delayNsFor(prev, move, t2 - 1, -1), 320 * MS);
        QCOMPARE(GlidePlan::speedFor(prev, move, t2 - 1, -1), 1.0);
        // From the move on: the move, and continuous across the boundary.
        QCOMPARE(GlidePlan::delayNsFor(prev, move, t2, -1), 320 * MS);
        NEAR("t2", 0.97, GlidePlan::speedFor(prev, move, t2, -1), 1e-12);
        qint64 later = t2 + 1000 * MS;
        QCOMPARE(GlidePlan::delayNsFor(prev, move, later, -1), jround(move.delayAtMs(later) * MS));
        QCOMPARE(GlidePlan::delayNsFor(prev, move, move.endHostNs() + 1, -1), 400 * MS);

        // With a floor of 190 ms: at the floor early in prev, then the same line.
        qint64 floor = 190 * MS;
        QCOMPARE(GlidePlan::delayNsFor(prev, move, T, floor), floor);
        QCOMPARE(GlidePlan::speedFor(prev, move, T, floor), 1.0);
        QCOMPARE(GlidePlan::delayNsFor(prev, move, prev.endHostNs() - 1000 * MS, floor),
                 jround(prev.delayAtMs(prev.endHostNs() - 1000 * MS) * MS));
        QCOMPARE(GlidePlan::delayNsFor(prev, move, t2 - 1, floor), 320 * MS);
        QCOMPARE(GlidePlan::delayNsFor(prev, move, t2, floor), 320 * MS);

        // No prev: the move alone, before its time too.
        QCOMPARE(GlidePlan::delayNsFor(none, move, T, -1), 320 * MS);

        // The plan a writer publishes for the picture says the same.
        GlidePlan plan(prev, move, floor, true);
        QCOMPARE(plan.delayNs(T), floor);
        QVERIFY(plan.atFloor(T));
        QCOMPARE(plan.delayNs(later), GlidePlan::delayNsFor(prev, move, later, floor));
        NEAR("plan", 0.97, plan.speed(t2), 1e-12);
        QVERIFY(plan.scheduled);
    }

    void aJoinerIsATvTheLineIsWellBehind()
    {
        qint64 floor = 190 * MS;
        qint64 jump = 20 * MS;
        DelayMove up(0, 320, T, 3.0);
        // Others already at 320: joins.
        QVERIFY(GlidePlan::isJoiner(none, DelayMove::hold(320), T, floor, jump));
        // Announced but not started: nobody is behind yet.
        QVERIFY(!GlidePlan::isJoiner(none, up, T - 1000 * MS, floor, jump));
        // Mid-glide, the line at 100 ms, below this player's floor: it waits there for the line.
        qint64 at100 = T + jround(100 * MS / RISE);
        NEAR("at100", 100 * MS, GlidePlan::lineNs(none, up, at100), 1);
        QVERIFY(!GlidePlan::isJoiner(none, up, at100, floor, jump));
        // Within nudging of its floor: not.
        QVERIFY(!GlidePlan::isJoiner(none, up, T + jround(205 * MS / RISE), floor, jump));
        // Mid-glide, the line at 250 ms: joins.
        QVERIFY(GlidePlan::isJoiner(none, up, T + jround(250 * MS / RISE), floor, jump));
        // Mid-glide of a move between two delays: joins.
        DelayMove between(320, 400, T, 3.0);
        QVERIFY(between.gliding(T + 1000 * MS));
        QVERIFY(GlidePlan::isJoiner(none, between, T + 1000 * MS, floor, jump));
        // Alone: never.
        QVERIFY(!GlidePlan::isJoiner(none, DelayMove::hold(0), T, floor, jump));
    }

    void aTvWhoseFloorIsAboveALineAlreadyAtDJoins()
    {
        qint64 floor = 550 * MS;
        qint64 jump = 20 * MS;
        // Others already at 320, this player (Bluetooth) cannot make it: a joiner, muted.
        QVERIFY(GlidePlan::isJoiner(none, DelayMove::hold(320), T, floor, jump));
        // Within nudging of the line: not.
        QVERIFY(!GlidePlan::isJoiner(none, DelayMove::hold(320), T, 335 * MS, jump));
        // A finished 0 -> 320 glide is a group at D.
        DelayMove up(0, 320, T, 3.0);
        QVERIFY(GlidePlan::isJoiner(none, up, up.endHostNs(), floor, jump));
        // Mid 0 -> 320 glide, the line below its floor: start of play, the accepted echo.
        qint64 at100 = T + jround(100 * MS / RISE);
        QVERIFY(!GlidePlan::isJoiner(none, up, at100, floor, jump));
        // Mid-glide between two delays: the group was at D already.
        DelayMove between(320, 400, T, 3.0);
        QVERIFY(GlidePlan::isJoiner(none, between, T + 1000 * MS, floor, jump));
        // Under prev: a finished rise before the next move.
        DelayMove next(320, 500, up.endHostNs() + 10'000 * MS, 3.0);
        QVERIFY(GlidePlan::isJoiner(up, next, up.endHostNs() + 1000 * MS, floor, jump));
        // Alone: never.
        QVERIFY(!GlidePlan::isJoiner(none, DelayMove::hold(0), T, floor, jump));
    }

    void theLineReachesAFloorWithinJumpMs()
    {
        qint64 jump = 20 * MS;
        QVERIFY(!GlidePlan::lineAtFloor(none, DelayMove::hold(320), T, 550 * MS, jump));
        QVERIFY(GlidePlan::lineAtFloor(none, DelayMove::hold(530), T, 550 * MS, jump));
        QVERIFY(GlidePlan::lineAtFloor(none, DelayMove::hold(600), T, 550 * MS, jump));
        DelayMove up(320, 570, T, 3.0);
        QVERIFY(!GlidePlan::lineAtFloor(none, up, T + jround(100 * MS / RISE), 550 * MS, jump));
        QVERIFY(GlidePlan::lineAtFloor(none, up, T + jround(215 * MS / RISE), 550 * MS, jump));
    }

    // --- PlanFloor ---

    void asSoonAsItCanTheFloorIsTheMeasurementTakenOnTheWayToD()
    {
        PlanFloor floor;
        QCOMPARE(floor.asSoon(true, -1), -1LL);
        QCOMPARE(floor.asSoon(true, 550 * MS), 550 * MS);
        // Playing alone, once is enough.
        QCOMPARE(floor.asSoon(false, 600 * MS), 550 * MS);
        QCOMPARE(floor.asSoon(true, 580 * MS), 580 * MS);
    }

    void atDTheScheduledEstimateIsTakenOnceASecond()
    {
        qint64 estimate = 0;
        int asked = 0;
        auto scheduled = [&](qint64) { asked++; return estimate; };
        const qint64 T0 = 100 * S;
        PlanFloor floor;
        floor.asSoon(true, 550 * MS);
        estimate = 300 * MS;
        // Its first packet at D decides on the as-soon floor; the estimate follows a second later.
        QCOMPARE(floor.atD(T0, scheduled, false), 550 * MS);
        QCOMPARE(floor.atD(T0 + 999 * MS, scheduled, false), 550 * MS);
        QCOMPARE(asked, 0);
        QCOMPARE(floor.atD(T0 + S, scheduled, false), 300 * MS);
        estimate = 310 * MS;
        QCOMPARE(floor.atD(T0 + 1500 * MS, scheduled, false), 300 * MS);
        QCOMPARE(floor.atD(T0 + 2 * S, scheduled, false), 310 * MS);
        QCOMPARE(asked, 2);
        // No estimate (the base lost): the floor stays.
        estimate = -1;
        QCOMPARE(floor.atD(T0 + 3 * S, scheduled, false), 310 * MS);
    }

    void aRouteOrOffsetChangeTakesTheEstimateAtOnce()
    {
        qint64 estimate = 520 * MS;
        auto scheduled = [&](qint64) { return estimate; };
        const qint64 T0 = 100 * S;
        PlanFloor floor;
        floor.asSoon(true, 550 * MS);
        floor.atD(T0, scheduled, false);
        // Bluetooth to HDMI: D falls with the new floor, not a second later.
        estimate = 120 * MS;
        QCOMPARE(floor.atD(T0 + 100 * MS, scheduled, true), 120 * MS);
    }

    void backToAsSoonAsItCanAndAtDAgainStartsAfresh()
    {
        qint64 estimate = 300 * MS;
        auto scheduled = [&](qint64) { return estimate; };
        const qint64 T0 = 100 * S;
        PlanFloor floor;
        floor.asSoon(true, 550 * MS);
        floor.atD(T0, scheduled, false);
        floor.atD(T0 + S, scheduled, false);
        QCOMPARE(floor.asSoon(true, 400 * MS), 400 * MS);
        QCOMPARE(floor.atD(T0 + 5 * S, scheduled, false), 400 * MS);
        QCOMPARE(floor.atD(T0 + 6 * S, scheduled, false), 300 * MS);
    }

    void thePlanRebuiltFromARefreshedFloorFollowsTheLine()
    {
        // Floor 550 measured as soon as it could, against a line at 320: an echo of 230 ms.
        qint64 estimate = 0;
        auto scheduled = [&](qint64) { return estimate; };
        const qint64 T0 = 100 * S;
        PlanFloor floor;
        DelayMove at320 = DelayMove::hold(320);
        GlidePlan plan(none, at320, floor.asSoon(true, 550 * MS), true);
        QCOMPARE(plan.delayNs(T0), 550 * MS);
        estimate = 300 * MS;
        floor.atD(T0, scheduled, false);
        plan = GlidePlan(none, at320, floor.atD(T0 + S, scheduled, false), true);
        QCOMPARE(plan.delayNs(T0 + S), 320 * MS);
    }
    // --- JoinGate ---

    void aJoinerIsHeldWhileTheHostsSoundStarts()
    {
        const qint64 TIMEOUT = 30 * S, T0 = 100 * S;
        JoinGate gate;
        // Moonlight's sound, scheduled at D (its estimated base), the host's sound starting.
        for (qint64 t = 0; t < 2 * S; t += S / 10) {
            if (gate.undecided() && CaptureSchedule::mayDecideJoin(false, true)) {
                gate.decide(false);
            }
            QVERIFY2(gate.step(true, true, true, false, T0 + t, TIMEOUT), qPrintable(QString("held at %1").arg(t)));
        }
        QVERIFY(gate.undecided());
        // The host's sound plays: its first packet at D decides; a joiner is let go once in step on the line.
        QVERIFY(CaptureSchedule::mayDecideJoin(true, false));
        gate.decide(true);
        QVERIFY(gate.step(true, false, false, false, T0 + 3 * S, TIMEOUT));
        QVERIFY(!gate.step(true, true, true, false, T0 + 5 * S, TIMEOUT));

        // The host's sound never comes: Moonlight's decides, as in stage 1.
        QVERIFY(CaptureSchedule::mayDecideJoin(false, false));
        // A host's sound that only ever starts is bounded by joinTimeoutS.
        JoinGate stuck;
        QVERIFY(stuck.step(true, true, true, false, T0, TIMEOUT));
        QVERIFY(!CaptureSchedule::mayDecideJoin(false, true));
        QVERIFY(!stuck.step(true, true, true, false, T0 + 31 * S, TIMEOUT));
    }

    void undecidedTimesOutAndPlaysAsSoonAsItCan()
    {
        const qint64 TIMEOUT = 30 * S, T0 = 100 * S;
        // The clock never converges: the player is never scheduled, so never decided.
        JoinGate gate;
        QVERIFY(gate.step(true, false, false, false, T0, TIMEOUT));
        QVERIFY(gate.step(true, false, false, false, T0 + 29 * S, TIMEOUT));
        QVERIFY(!gate.step(true, false, false, false, T0 + 31 * S, TIMEOUT));
        QVERIFY(gate.settled());
        QVERIFY(gate.joining() == JoinGate::Joining::NotJoining);
        // Not decided again, nor held again, once the clock does converge.
        QVERIFY(!gate.undecided());
        gate.decide(true);
        QVERIFY(gate.joining() == JoinGate::Joining::NotJoining);
        QVERIFY(!gate.step(true, false, true, false, T0 + 40 * S, TIMEOUT));
    }

    void theTimeoutCountsFromTheFirstHoldNotFromTheDecision()
    {
        const qint64 TIMEOUT = 30 * S, T0 = 100 * S;
        JoinGate gate;
        QVERIFY(gate.step(true, false, false, false, T0, TIMEOUT));
        gate.decide(true);
        QVERIFY(gate.step(true, false, false, false, T0 + 20 * S, TIMEOUT));
        QVERIFY(!gate.step(true, false, false, false, T0 + 31 * S, TIMEOUT));
    }

    void joiningTimesOut()
    {
        const qint64 TIMEOUT = 30 * S, T0 = 100 * S;
        JoinGate gate;
        gate.decide(true);
        QVERIFY(gate.joining() == JoinGate::Joining::Joining);
        QVERIFY(gate.step(true, false, true, false, T0, TIMEOUT));
        QVERIFY(gate.step(true, false, true, false, T0 + 30 * S, TIMEOUT));
        QVERIFY(!gate.step(true, false, true, false, T0 + 30 * S + 1, TIMEOUT));
        QVERIFY(gate.settled());
    }

    void joiningReleasesWhenInStep()
    {
        const qint64 TIMEOUT = 30 * S, T0 = 100 * S;
        JoinGate gate;
        gate.decide(true);
        QVERIFY(gate.step(true, false, true, false, T0, TIMEOUT));
        QVERIFY(gate.step(true, false, true, false, T0 + S, TIMEOUT));
        QVERIFY(!gate.step(true, true, true, false, T0 + 2 * S, TIMEOUT));
        QVERIFY(gate.settled());
        // Settled: not held again this stream, in step or not.
        QVERIFY(!gate.step(true, false, false, false, T0 + 3 * S, TIMEOUT));
    }

    void aJoinerAboveTheLineWaitsForTheLineToReachItsFloor()
    {
        const qint64 TIMEOUT = 30 * S, T0 = 100 * S;
        // In step at its floor, but the line is still below it.
        JoinGate gate;
        gate.decide(true);
        QVERIFY(gate.step(true, true, false, false, T0, TIMEOUT));
        QVERIFY(gate.step(true, true, false, false, T0 + 10 * S, TIMEOUT));
        QVERIFY(!gate.step(true, true, true, false, T0 + 13 * S, TIMEOUT));
    }

    void notJoiningSettlesAtOnce()
    {
        const qint64 TIMEOUT = 30 * S, T0 = 100 * S;
        JoinGate gate;
        QVERIFY(gate.step(true, false, false, false, T0, TIMEOUT)); // undecided: held
        gate.decide(false);
        QVERIFY(gate.joining() == JoinGate::Joining::NotJoining);
        QVERIFY(!gate.step(true, false, false, false, T0 + 1, TIMEOUT));
        QVERIFY(gate.settled());
    }

    void dToZeroReleases()
    {
        const qint64 TIMEOUT = 30 * S, T0 = 100 * S;
        JoinGate gate;
        gate.decide(true);
        QVERIFY(gate.step(true, false, true, false, T0, TIMEOUT));
        // The move goes to 0 and brings it to its floor: it plays as soon as it can, heard.
        QVERIFY(!gate.step(false, false, true, false, T0 + S, TIMEOUT));
        // Heard alone a while, it settles.
        QVERIFY(!gate.step(false, false, true, true, T0 + 3 * S, TIMEOUT));
        QVERIFY(gate.settled());
        QVERIFY(!gate.step(true, false, false, false, T0 + 4 * S, TIMEOUT));
    }

    void playingAloneSettlesAndAJoinLaterIsAGlide()
    {
        const qint64 TIMEOUT = 30 * S, T0 = 100 * S;
        JoinGate gate;
        QVERIFY(!gate.step(false, false, false, false, T0, TIMEOUT));
        QVERIFY(!gate.settled());
        QVERIFY(!gate.step(false, false, false, true, T0 + 2 * S, TIMEOUT));
        QVERIFY(gate.settled());
        QVERIFY(!gate.undecided());
        QVERIFY(!gate.step(true, false, false, false, T0 + 3 * S, TIMEOUT));
    }

    // --- LatencyStats ---

    void percentilesOfAKnownSpread()
    {
        LatencyStats stats(30);
        for (int i = 1; i <= 100; i++) {
            stats.add(i * 10 * MS, i * MS);
        }
        NEAR("p50", 50 * MS, stats.percentileNs(1000 * MS, 0.50), MS);
        NEAR("p95", 95 * MS, stats.percentileNs(1000 * MS, 0.95), MS);
        NEAR("jitter", 45 * MS, stats.jitterNs(1000 * MS), MS);
    }

    void emptyIsMinusOne()
    {
        QCOMPARE(LatencyStats(30).percentileNs(0, 0.5), -1LL);
        QCOMPARE(LatencyStats(30).jitterNs(0), 0LL);
    }

    void oldSamplesFallOut()
    {
        LatencyStats stats(30);
        for (int i = 0; i < 100; i++) {
            stats.add(i * 10 * MS, 500 * MS);
        }
        for (int i = 0; i < 100; i++) {
            stats.add(40 * S + i * 10 * MS, 10 * MS);
        }
        QCOMPARE(stats.percentileNs(41 * S, 0.95), 10 * MS);
    }

    void aSpikeBarelyMovesP95()
    {
        LatencyStats stats(30);
        qint64 t = 0;
        for (int i = 0; i < 6000; i++) {
            stats.add(t += 5 * MS, 10 * MS);
        }
        for (int i = 0; i < 20; i++) {
            stats.add(t += 5 * MS, 400 * MS);
        }
        QCOMPARE(stats.percentileNs(t, 0.95), 10 * MS);
    }

    void aNewWindowKeepsTheSamplesItCovers()
    {
        LatencyStats stats(30);
        for (int i = 0; i < 100; i++) {
            stats.add(i * 10 * MS, 500 * MS);
        }
        for (int i = 0; i < 400; i++) {
            stats.add(40 * S + i * 2 * MS, 10 * MS);
        }
        QCOMPARE(stats.percentileNs(41 * S, 0.95), 10 * MS);
        // Longer: the older samples count again.
        stats.setWindowS(60);
        QCOMPARE(stats.percentileNs(41 * S, 0.95), 500 * MS);
        // Shorter: only the latest it has room for (400 a second) are kept, in order.
        stats.setWindowS(1);
        stats.setWindowS(60);
        QCOMPARE(stats.percentileNs(41 * S, 0.95), 10 * MS);
        QCOMPARE(stats.percentileNs(41 * S, 0.0), 10 * MS);
        auto both = stats.percentilesNs(41 * S, {0.5, 0.95});
        QCOMPARE(both.size(), size_t(2));
    }

    // --- MediaSchedule ---

    void theBaseIsFoundFromTheFastestArrivals()
    {
        MediaSchedule schedule;
        qint64 base = 7'000'000'000LL;
        QVERIFY(!schedule.baseNs(0));
        qint64 now = stream(schedule, base, 123 * MS, 600'000, 8 * MS, 2000, 0);
        std::optional<qint64> found = schedule.baseNs(now);
        QVERIFY(found);
        // The base and the fastest delivery, which every player has too.
        NEAR("base", base + 600'000, *found, 50'000);
        // And how late one can be.
        NEAR("late", 8 * MS, schedule.lateNs(now), MS);
    }

    void reportsTypicalLateness()
    {
        MediaSchedule schedule;
        QCOMPARE(schedule.latePercentileNs(0, 0.95), 0);
        qint64 now = stream(schedule, 7'000'000'000LL, 123 * MS, 600'000, 8 * MS, 2000, 0);
        // A third of packets queue by up to 8 ms evenly, so the median is on
        // the fastest and p95 is the 85th percent of that: 6.8 ms.
        NEAR("p50", 0, schedule.latePercentileNs(now, 0.50), MS);
        NEAR("p95", 6'800'000, schedule.latePercentileNs(now, 0.95), MS);
        std::vector<qint64> both = schedule.latePercentilesNs(now, {0.50, 0.95});
        QCOMPARE(both[1], schedule.latePercentileNs(now, 0.95));
    }

    void aFastPacketDoesNotShiftOlderSamples()
    {
        MediaSchedule schedule;
        qint64 now = steady(schedule, 1, 4000, 10 * MS);
        qint64 before = schedule.latePercentileNs(now, 0.50);
        NEAR("before", 10 * MS, before, MS);
        qint64 ts = 5LL * 4001 * MS;
        qint64 local = now + 5 * MS;
        schedule.arrived(ts, local + 50 * MS - 18 * MS, local);
        NEAR("after", before, schedule.latePercentileNs(local, 0.50), MS);
    }

    void aSpikeThroughMediaScheduleBarelyMovesP95()
    {
        MediaSchedule schedule;
        qint64 now = steady(schedule, 1, 3000, 10 * MS);
        for (int i = 3001; i < 3021; i++) {
            qint64 ts = 5LL * i * MS;
            now = 1'000'000'000LL + ts + 400 * MS;
            schedule.arrived(ts, now + 50 * MS, now);
        }
        NEAR("p95", 10 * MS, schedule.latePercentileNs(now, 0.95), MS);
    }

    void howLateTheStartWasIsForgotten()
    {
        MediaSchedule schedule;
        // The first packets queued while the stream started: 700 ms late.
        for (int i = 0; i < 20; i++) {
            schedule.arrived(5LL * i * MS, 700 * MS + 5LL * i * MS, 5LL * i * MS);
        }
        qint64 now = stream(schedule, 0, 0, MS, 0, 400, 100);
        QCOMPARE(schedule.pastStart(now), false);
        NEAR("start", 699 * MS, schedule.lateNs(now), 2 * MS);
        // Once the window has moved past them, late is how late packets are.
        now = stream(schedule, 0, 0, MS, 0, 2400, 100);
        QCOMPARE(schedule.pastStart(now), true);
        NEAR("later", 0, schedule.lateNs(now), MS);
    }

    void typicallyLateLeavesOutOneLateBurst()
    {
        MediaSchedule schedule;
        qint64 now = stream(schedule, 0, 0, MS, 0, 2000, 0);
        // One packet half a second late.
        schedule.arrived(10'000 * MS, 10'500 * MS, now);
        NEAR("late", 499 * MS, schedule.lateNs(now), MS);
        NEAR("typical", 0, schedule.typicalLateNs(now), MS);
    }

    void theBaseIsKnownAfterALongStretchOnlyIfArrivalsKeptComing()
    {
        qint64 base = 7'000 * MS;
        MediaSchedule fed;
        qint64 end = stream(fed, base, 0, 3 * MS, 10 * MS, 12'000, 0); // a minute of 5 ms packets
        QVERIFY(fed.baseNs(end));
        QCOMPARE(*fed.baseNs(end), base + 3 * MS);

        MediaSchedule unfed;
        qint64 stopped = stream(unfed, base, 0, 3 * MS, 10 * MS, 200, 0);
        QVERIFY(unfed.baseNs(stopped));
        QVERIFY(!unfed.baseNs(stopped + 11'000 * MS));
    }

    void notEnoughArrivalsIsNoBase()
    {
        MediaSchedule schedule;
        qint64 now = stream(schedule, 0, 0, MS, 0, MediaSchedule::kMinArrivals - 1, 0);
        QVERIFY(!schedule.baseNs(now));
        QCOMPARE(schedule.lateNs(now), 0);
    }

    void theBaseFollowsTheSoundCardsClock()
    {
        // Its clock 100 ppm slow against the host's: host time per ts grows.
        MediaSchedule schedule;
        qint64 local = 0;
        for (int i = 0; i < 60 * 200; i++) {
            qint64 ts = 5LL * i;
            qint64 host = ts * MS + jround(double(ts * MS) * 1e-4) + MS;
            local = host;
            schedule.arrived(ts * MS, host, local);
        }
        // A minute in, 6 ms have built up; the window holds the last 10 s.
        qint64 expected = jround(double(60'000 * MS) * 1e-4) + MS;
        NEAR("base", expected, *schedule.baseNs(local), jround(double(10'000 * MS) * 1e-4) + 1);
    }

    void aSampleIsDueItsTimestampAndTheDelayAfterTheBase()
    {
        QCOMPARE(MediaSchedule::dueNs(1'000 * MS, 40, 0, 48000, 80), 1'000 * MS + (40 + 80) * MS);
        // 240 frames into a packet at 48 kHz is 5 ms on.
        QCOMPARE(MediaSchedule::dueNs(1'000 * MS, 40, 240, 48000, 80), 1'000 * MS + (40 + 80 + 5) * MS);
    }

    void aVideoTimestampIsNinetyKilohertz()
    {
        QCOMPARE(MediaSchedule::videoNs(90'000), 1'000'000'000LL);
        // Past 32 bits, unwrapped by the caller.
        QCOMPARE(MediaSchedule::videoNs((1LL << 32) + 90'000), ((1LL << 32) + 90'000) * 1'000'000LL / 90);
    }

    void smallErrorsGoAFrameAtATimeLargeOnesAtOnce()
    {
        QCOMPARE(MediaSchedule::correction(100'000, 48000), 0);
        QCOMPARE(MediaSchedule::correction(-100'000, 48000), 0);
        QCOMPARE(MediaSchedule::correction(2 * MS, 48000), 1);
        QCOMPARE(MediaSchedule::correction(-2 * MS, 48000), -1);
        // 20 ms late: skip 960 frames; 20 ms early: add as many.
        QCOMPARE(MediaSchedule::correction(20 * MS, 48000), 960);
        QCOMPARE(MediaSchedule::correction(-20 * MS, 48000), -960);
    }

    void theJumpThresholdIsTheHosts()
    {
        // jumpMs 40: 30 ms off is still a frame at a time.
        QCOMPARE(MediaSchedule::correction(30 * MS, 48000, 40 * MS), 1);
        QCOMPARE(MediaSchedule::correction(-30 * MS, 48000, 40 * MS), -1);
        QCOMPARE(MediaSchedule::correction(40 * MS, 48000, 40 * MS), 1920);
        // jumpMs 0 does not make every wobble a jump.
        QCOMPARE(MediaSchedule::correction(MS + MS / 2, 48000, 0), 1);
        QCOMPARE(MediaSchedule::correction(MS / 2, 48000, 0), 0);
    }

    void underTheJumpNudgesGrowWithTheError()
    {
        // A frame per 2.5 ms of error, at most maxNudge: 20 ms settles in
        // about 1.5 s rather than 5 s at a frame a packet.
        QCOMPARE(MediaSchedule::correction(2 * MS, 48000, 20 * MS, 4), 1);
        QCOMPARE(MediaSchedule::correction(3 * MS, 48000, 20 * MS, 4), 2);
        QCOMPARE(MediaSchedule::correction(7 * MS, 48000, 20 * MS, 4), 3);
        QCOMPARE(MediaSchedule::correction(10 * MS, 48000, 20 * MS, 4), 4);
        QCOMPARE(MediaSchedule::correction(19 * MS, 48000, 20 * MS, 4), 4);
        QCOMPARE(MediaSchedule::correction(-10 * MS, 48000, 20 * MS, 4), -4);
        QCOMPARE(MediaSchedule::correction(MS / 2, 48000, 20 * MS, 4), 0);
        // At or past the jump, all at once, as before.
        QCOMPARE(MediaSchedule::correction(20 * MS, 48000, 20 * MS, 4), 960);
        // maxNudge 1 is a frame a packet (Android's).
        QCOMPARE(MediaSchedule::correction(10 * MS, 48000, 20 * MS, 1), 1);
    }

    void theScheduleTakesANewReportWindow()
    {
        MediaSchedule schedule(30);
        QCOMPARE(schedule.reportWindowS(), 30);
        schedule.setReportWindowS(120);
        QCOMPARE(schedule.reportWindowS(), 120);
    }

    // --- TimeStretch ---

    void speedOneIsUntouched()
    {
        JavaRandom random(1);
        std::vector<int16_t> pcm(2 * 5000);
        for (auto& v : pcm) {
            v = int16_t(random.nextInt(65536));
        }
        TimeStretch stretch(RATE, 2);
        QVERIFY(run(stretch, pcm, 2, 1.0) == pcm);
    }

    void lengthFollowsSpeed()
    {
        JavaRandom random(2);
        std::vector<int16_t> pcm(static_cast<size_t>(RATE * 10 * 2));
        for (auto& v : pcm) {
            v = int16_t(random.nextInt(20000) - 10000);
        }
        TimeStretch stretch(RATE, 2);
        std::vector<int16_t> out = run(stretch, pcm, 2, 0.97);
        double seconds = out.size() / 2.0 / RATE;
        NEAR("seconds", 10 / 0.97, seconds, 0.010);
    }

    void pitchIsKept()
    {
        std::vector<int16_t> in = sine(1000, 5, 1);
        TimeStretch stretch(RATE, 1);
        std::vector<int16_t> out = run(stretch, in, 1, 1.03);
        double inRate = zeroCrossings(in, 1) / (in.size() / double(RATE));
        double outRate = zeroCrossings(out, 1) / (out.size() / double(RATE));
        NEAR("pitch", inRate, outRate, inRate * 0.005);
    }

    void speedIsClamped()
    {
        JavaRandom random(4);
        std::vector<int16_t> pcm(static_cast<size_t>(RATE * 3));
        for (auto& v : pcm) {
            v = int16_t(random.nextInt(20000) - 10000);
        }
        TimeStretch a(RATE, 1), b(RATE, 1);
        QVERIFY(run(a, pcm, 1, 1.03) == run(b, pcm, 1, 1.2));
    }

    void stereoStaysAligned()
    {
        JavaRandom random(5);
        std::vector<int16_t> pcm(static_cast<size_t>(RATE * 2 * 2));
        for (size_t i = 0; i < pcm.size(); i += 2) {
            pcm[i] = pcm[i + 1] = int16_t(random.nextInt(20000) - 10000);
        }
        TimeStretch stretch(RATE, 2);
        std::vector<int16_t> out = run(stretch, pcm, 2, 0.98);
        QVERIFY(!out.empty());
        for (size_t i = 0; i < out.size(); i += 2) {
            QCOMPARE(out[i], out[i + 1]);
        }
    }

    void heldFramesAccountsForEverything()
    {
        JavaRandom random(6);
        TimeStretch stretch(RATE, 2);
        double expected = 0;
        qint64 emitted = 0;
        for (double speed : {0.97, 1.0, 1.03, 1.0, 0.97}) {
            for (int k = 0; k < 40; k++) {
                std::vector<int16_t> pcm(2 * 1000);
                for (auto& v : pcm) {
                    v = int16_t(random.nextInt(20000) - 10000);
                }
                emitted += qint64(stretch.process(pcm.data(), 0, 1000, speed).size()) / 2;
                expected += 1000 / speed;
                NEAR("held", expected, emitted + stretch.heldFrames(), 960);
            }
        }
        emitted += qint64(stretch.flush().size()) / 2;
        QCOMPARE(stretch.heldFrames(), 0);
        NEAR("emitted", expected, emitted, 960);
    }

    void returningToSpeedOneIsSeamless()
    {
        TimeStretch stretch(RATE, 1);
        std::vector<int16_t> out;
        double expected = 0;
        int n = 0;
        for (double speed : {1.03, 1.0, 0.97, 1.0}) {
            for (int k = 0; k < 100; k++) {
                std::vector<int16_t> pcm(480);
                for (int i = 0; i < 480; i++, n++) {
                    pcm[size_t(i)] = int16_t(int(12000 * std::sin(2 * M_PI * 440 * n / RATE)));
                }
                out = concat(out, stretch.process(pcm.data(), 0, 480, speed));
                expected += 480 / speed;
            }
        }
        out = concat(out, stretch.flush());
        double limit = 1.5 * 12000 * 2 * M_PI * 440 / RATE;
        for (size_t i = 1; i < out.size(); i++) {
            QVERIFY2(std::abs(out[i] - out[i - 1]) <= limit, qPrintable(QString("step at %1").arg(i)));
        }
        NEAR("length", expected / RATE, out.size() / double(RATE), 0.010);
    }

    void processIntoGivesTheSameSoundInOneBuffer()
    {
        JavaRandom random(9);
        TimeStretch a(RATE, 2), b(RATE, 2);
        const int16_t* buffer = nullptr;
        int bufferFrames = 0;
        for (double speed : {1.0, 0.97, 1.0, 1.03, 1.0}) {
            for (int k = 0; k < 30; k++) {
                std::vector<int16_t> pcm(2 * 240);
                for (auto& v : pcm) {
                    v = int16_t(random.nextInt(20000) - 10000);
                }
                std::vector<int16_t> expected = a.process(pcm.data(), 0, 240, speed);
                int frames = b.processInto(pcm.data(), 0, 240, speed);
                QCOMPARE(int(expected.size()) / 2, frames);
                QVERIFY(std::vector<int16_t>(b.output(), b.output() + frames * 2) == expected);
                if (buffer && frames > 0 && frames <= bufferFrames) {
                    // Reused, not made afresh, once it is big enough.
                    QVERIFY(buffer == b.output());
                }
                if (b.output() != buffer) {
                    buffer = b.output();
                    bufferFrames = frames;
                }
                bufferFrames = std::max(bufferFrames, frames);
                QCOMPARE(a.heldFrames(), b.heldFrames());
            }
        }
    }

    void theEndOfAGlideHandsOutEverythingSoTheNextPacketFollowsOn()
    {
        TimeStretch stretch(8000, 1);
        int n = 0;
        for (int k = 0; k < 25; k++, n += 40) {
            stretch.process(ramp(n, 40).data(), 0, 40, 1.03);
        }
        // What it holds comes out to the last frame fed, nothing left out.
        std::vector<int16_t> rest = stretch.flush();
        QVERIFY(!rest.empty());
        for (size_t i = 1; i < rest.size(); i++) {
            QCOMPARE(rest[i], int16_t(rest[i - 1] + 1));
        }
        QCOMPARE(int(rest.back()), n - 1);
        // The next packet, raw, follows on from it.
        std::vector<int16_t> next = stretch.process(ramp(n, 40).data(), 0, 40, 1.0);
        QCOMPARE(int(next[0]), n);
    }

    void aGlideTooShortToStartHandsOutEverythingItWasFed()
    {
        TimeStretch stretch(8000, 1);
        // Under one 20 ms frame (160 frames here): not started; faster, it must still not drop any.
        QCOMPARE(stretch.process(ramp(0, 100).data(), 0, 100, 1.03).size(), size_t(0));
        std::vector<int16_t> rest = stretch.flush();
        QCOMPARE(rest.size(), size_t(100));
        for (size_t i = 1; i < rest.size(); i++) {
            QCOMPARE(rest[i], int16_t(rest[i - 1] + 1));
        }
        QCOMPARE(int(rest.back()), 99);
    }

    void floatMatchesShort()
    {
        auto withinOneLsb = [](const char* what, const int16_t* expected, size_t count, const float* got) {
            for (size_t i = 0; i < count; i++) {
                double lsb = std::abs(expected[i] - got[i] * 32768.0);
                if (lsb > 1) {
                    return QString("%1: %2 LSB off at %3").arg(what).arg(lsb).arg(i);
                }
            }
            return QString();
        };
        JavaRandom random(11);
        TimeStretch shorts(RATE, 2), floats(RATE, 2);
        const float* buffer = nullptr;
        int bufferFrames = 0;
        int n = 0;
        for (double speed : {1.0, 0.97, 1.0, 1.03, 0.99, 1.0}) {
            for (int k = 0; k < 40; k++) {
                std::vector<int16_t> pcm(2 * 480);
                for (int i = 0; i < 480; i++, n++) {
                    double wave = 14000 * std::sin(2 * M_PI * 330 * n / RATE);
                    int16_t v = int16_t(int(wave + random.nextInt(4000) - 2000));
                    pcm[size_t(2 * i)] = v;
                    pcm[size_t(2 * i + 1)] = int16_t(v / 2);
                }
                int s = shorts.processInto(pcm.data(), 0, 480, speed);
                std::vector<float> f32 = toFloat(pcm);
                int f = floats.processInto(f32.data(), 0, 480, speed);
                QCOMPARE(s, f);
                QString off = withinOneLsb("frames", shorts.output(), size_t(s * 2), floats.floatOutput());
                QVERIFY2(off.isEmpty(), qPrintable(off));
                QCOMPARE(shorts.heldFrames(), floats.heldFrames());
                if (buffer && f > 0 && f <= bufferFrames) {
                    QVERIFY(buffer == floats.floatOutput());
                }
                if (floats.floatOutput() != buffer) {
                    buffer = floats.floatOutput();
                    bufferFrames = f;
                }
                bufferFrames = std::max(bufferFrames, f);
            }
            if (speed == 0.99) {
                // The end of a glide hands out the same in either.
                std::vector<int16_t> rest = shorts.flush();
                std::vector<float> restF = floats.flushFloat();
                QCOMPARE(rest.size(), restF.size());
                QString off = withinOneLsb("the flush", rest.data(), rest.size(), restF.data());
                QVERIFY2(off.isEmpty(), qPrintable(off));
            }
        }
        // As a whole, too.
        std::vector<int16_t> pcm = sine(1000, 2, 1);
        TimeStretch whole(RATE, 1);
        std::vector<int16_t> wholeOut = run(whole, pcm, 1, 1.03);
        TimeStretch one(RATE, 1);
        std::vector<float> in = toFloat(pcm);
        std::vector<float> all;
        for (int at = 0; at < int(in.size()); at += 1000) {
            all = concat(all, one.process(in.data(), at, std::min(1000, int(in.size()) - at), 1.03));
        }
        all = concat(all, one.flushFloat());
        QCOMPARE(wholeOut.size(), all.size());
        QString off = withinOneLsb("the whole", wholeOut.data(), wholeOut.size(), all.data());
        QVERIFY2(off.isEmpty(), qPrintable(off));
    }

    // --- RebuildAtD ---

    void aRebuildAtDTakesNoAsSoonDetour()
    {
        const qint64 T0 = 100'000 * MS;
        RebuildAtD r;
        // Playing at D, the sink is rebuilt: the new one has no time yet.
        r.rebuilt(true, T0);
        // Each turn until its first time, the writer stays at D in silence, its packet kept,
        // the new sink muted: it never plays as soon as it can meanwhile.
        for (qint64 t = 0; t < 300; t += 5) {
            QVERIFY2(r.waits(true, false, T0 + t * MS), qPrintable(QString("turn at %1 ms").arg(t)));
            QVERIFY(r.muted());
        }
        // The sink says when it plays: straight to D (the early resync), still muted...
        QVERIFY(!r.waits(true, true, T0 + 300 * MS));
        QVERIFY(r.muted());
        QVERIFY(!r.waits(true, true, T0 + 305 * MS));
        QVERIFY(r.muted());
        // ...until its first packet at D plays.
        r.played();
        QVERIFY(!r.muted());
        QVERIFY(!r.waits(true, false, T0 + 310 * MS));
    }

    void aRebuildAsSoonAsItCanIsNotHeldAtD()
    {
        const qint64 T0 = 100'000 * MS;
        RebuildAtD r;
        r.rebuilt(false, T0);
        QVERIFY(!r.waits(true, false, T0));
        QVERIFY(!r.muted());
    }

    void leavingDEndsTheWait()
    {
        const qint64 T0 = 100'000 * MS;
        // A move to 0, the host's clock lost, the floor unknown: as soon as it can, heard.
        RebuildAtD r;
        r.rebuilt(true, T0);
        QVERIFY(r.waits(true, false, T0));
        QVERIFY(!r.waits(false, false, T0 + 5 * MS));
        QVERIFY(!r.muted());
        QVERIFY(!r.waits(true, false, T0 + 10 * MS));
        // Also once it has time but cannot play at D.
        r.rebuilt(true, T0);
        QVERIFY(!r.waits(false, true, T0 + 15 * MS));
        QVERIFY(!r.muted());
    }

    void aTrackThatNeverSaysIsHeardAfterASecond()
    {
        const qint64 T0 = 100'000 * MS;
        RebuildAtD r;
        r.rebuilt(true, T0);
        QVERIFY(r.waits(true, false, T0 + RebuildAtD::kMaxWaitNs));
        QVERIFY(!r.waits(true, false, T0 + RebuildAtD::kMaxWaitNs + 1));
        QVERIFY(!r.muted());
    }

    void aSecondRebuildWhileWaitingWaitsAfresh()
    {
        const qint64 T0 = 100'000 * MS;
        RebuildAtD r;
        r.rebuilt(true, T0);
        QVERIFY(r.waits(true, false, T0 + 900 * MS));
        // Still at D: the next rebuild waits as the first.
        r.rebuilt(true, T0 + 900 * MS);
        QVERIFY(r.waits(true, false, T0 + 1500 * MS));
        QVERIFY(r.muted());
    }

    // --- RouteOffset ---
    // switchesOffsetWhenTheRouteChanges needs a host and is in tst_playtogether.

    void routeNames()
    {
        // PipeWire's device.bus, device.form-factor and node.name.
        QCOMPARE(RouteOffset::routeOf("pci", "", "alsa_output.pci-0000_01_00.1.hdmi-stereo"), QString("hdmi"));
        QCOMPARE(RouteOffset::routeOf("pci", "", "alsa_output.pci-0000_01_00.1.hdmi-stereo-extra2"), QString("hdmi"));
        QCOMPARE(RouteOffset::routeOf("", "tv", ""), QString("hdmi"));
        QCOMPARE(RouteOffset::routeOf("bluetooth", "headphone", "bluez_output.AA_BB.1"), QString("bt"));
        QCOMPARE(RouteOffset::routeOf("pci", "internal", "alsa_output.pci-0000_00_1f.3.analog-stereo"), QString("speaker"));
        QCOMPARE(RouteOffset::routeOf("pci", "speaker", ""), QString("speaker"));
        QCOMPARE(RouteOffset::routeOf("usb", "headset", "alsa_output.usb-headset"), QString("other"));
        QCOMPARE(RouteOffset::routeOf("pci", "headphone", "alsa_output.pci.analog-stereo"), QString("other"));
        QCOMPARE(RouteOffset::routeOf("", "", ""), QString("other"));
    }

    void withNoPlayTogetherTheLocalOffsetIsUsed()
    {
        int local = 35;
        RouteOffset offsets([&local](const QString&) { return local; });
        QCOMPARE(offsets.offsetNs("hdmi"), 35 * MS);
        QCOMPARE(offsets.offsetNs("bt"), 35 * MS);
        // Read each time: a change on this player is the next one used.
        local = -10;
        QCOMPARE(offsets.offsetNs("hdmi"), -10 * MS);
    }

    // --- CaptureSchedule helpers ---

    void anEarlyJumpIsWaitedOutToWithin2ms()
    {
        auto waitOut = [](qint64 startNs, bool resync, int chunk) -> std::optional<qint64> {
            int rate = 48000;
            qint64 jumpNs = 20 * MS;
            qint64 error = startNs;
            for (int turn = 0; turn < 10'000; turn++) {
                int frames = CaptureSchedule::jumpFrames(error, rate, jumpNs, resync);
                if (frames >= -1) {
                    return error;
                }
                int silence = std::min(-frames, chunk);
                error += silence * 1'000'000'000LL / rate;
                resync = CaptureSchedule::stillResyncing(frames);
            }
            return std::nullopt; // never played
        };
        // Whatever the size, the jump goes on, a silence chunk at a time, until within 2 ms.
        for (qint64 ms : {3, 17, 21, 45, 120, 300, 700}) {
            for (bool resync : {false, true}) {
                for (int chunk : {240, 480}) {
                    std::optional<qint64> left = waitOut(-ms * MS, resync, chunk);
                    QVERIFY2(left, "never played");
                    if (ms > 20 || resync) {
                        QVERIFY2(std::abs(*left) < 2 * MS,
                                 qPrintable(QString("%1 ms early (resync %2, chunk %3): %4 ms left")
                                            .arg(ms).arg(resync).arg(chunk).arg(*left / 1e6)));
                    }
                }
            }
        }
        // Under jumpMs and not a resync it is no jump: the nudges take it, as before.
        QCOMPARE(*waitOut(-17 * MS, false, 240), -17 * MS);
        // Late is taken out at once, in one skip.
        QCOMPARE(CaptureSchedule::jumpFrames(45 * MS, 48000, 20 * MS, false), 45 * 48);
        QVERIFY(!CaptureSchedule::stillResyncing(45 * 48));
    }

    void silenceForAnEmptyQueueResyncsTheHostsSound()
    {
        QVERIFY(CaptureSchedule::starvedResyncs(true));
        QCOMPARE(CaptureSchedule::jumpFrames(3 * MS, 48000, 20 * MS, CaptureSchedule::starvedResyncs(true)), 3 * 48);
        QCOMPARE(CaptureSchedule::jumpFrames(3 * MS, 48000, 20 * MS, false), 1);
        // Moonlight's sound keeps its nudges, which take such a slip out in about a second.
        QVERIFY(!CaptureSchedule::starvedResyncs(false));
    }
};

int runSyncTests(int argc, char** argv)
{
    SyncTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_sync.moc"
