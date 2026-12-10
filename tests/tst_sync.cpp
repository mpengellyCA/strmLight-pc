#include "timepacket.h"

#include <QTest>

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
};

int runSyncTests(int argc, char** argv)
{
    SyncTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_sync.moc"
