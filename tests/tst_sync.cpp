#include "delaymove.h"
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
};

int runSyncTests(int argc, char** argv)
{
    SyncTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_sync.moc"
