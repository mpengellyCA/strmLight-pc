#include "delaymove.h"
#include "synctunables.h"
#include "timepacket.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTest>

#include <limits>

using namespace StrmQt;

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
        QFile file(":/vectors/delay-moves.json");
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
};

int runSyncTests(int argc, char** argv)
{
    SyncTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_sync.moc"
