#include "certpin.h"
#include "discovery.h"
#include "testutil.h"

#include <QUdpSocket>

#include <atomic>
#include <thread>

using namespace StrmQt;

namespace {
const QString kFpDisplay =
        "AB:CD:EF:01:23:45:67:89:AB:CD:EF:01:23:45:67:89:AB:CD:EF:01:23:45:67:89:AB:CD:EF:01:23:45:67:89";
const QString kFpHex = QString(kFpDisplay).remove(':').toLower();
const QByteArray kGood = "{\"service\":\"strmqt\",\"version\":1,\"name\":\"cachyos-minipc\","
                         "\"remotePort\":8338,\"sunshinePort\":48989,\"timePort\":8339,\"fingerprint\":\""
        + kFpDisplay.toUtf8() + "\"}";
}

class DiscoveryTest : public QObject
{
    Q_OBJECT

private slots:
    void readsAGoodReply()
    {
        DiscoveredHost host = Discovery::parseReply(kGood, "192.168.2.116");
        QVERIFY(!host.isNull());
        QCOMPARE(host.address, QString("192.168.2.116"));
        QCOMPARE(host.name, QString("cachyos-minipc"));
        QCOMPARE(host.remotePort, 8338);
        QCOMPARE(host.sunshinePort, 48989);
        QCOMPARE(host.timePort, 8339);
        QVERIFY(host.canStream());
        QCOMPARE(host.fingerprint, kFpHex);
    }

    void ignoresUnknownFieldsOfAnyKind()
    {
        QByteArray reply = "{ \"service\" : \"strmqt\", \"version\": 1, \"future\": {\"a\": [1, 2, {\"b\": null}]},"
                           " \"list\": [\"x\", true, false, null, -1.5e3], \"flag\": true, \"none\": null,"
                           " \"name\": \"Living room \\u00e9\", \"remotePort\": 9000, \"sunshinePort\": 50000 }\n";
        DiscoveredHost host = Discovery::parseReply(reply, "10.0.0.5");
        QVERIFY(!host.isNull());
        QCOMPARE(host.name, QString::fromUtf8("Living room é"));
        QCOMPARE(host.remotePort, 9000);
        QCOMPARE(host.sunshinePort, 50000);
        QVERIFY(host.fingerprint.isEmpty());
        QCOMPARE(host.timePort, 0);
    }

    void missingPortsAreDefaultedOrMarkTheHostAsUnableToStream()
    {
        DiscoveredHost host = Discovery::parseReply("{\"service\":\"strmqt\",\"version\":1}", "10.0.0.7");
        QVERIFY(!host.isNull());
        QCOMPARE(host.name, QString("10.0.0.7"));
        QCOMPARE(host.remotePort, Discovery::kDefaultRemotePort);
        QCOMPARE(host.sunshinePort, 0);
        QVERIFY(!host.canStream());
    }

    void unusablePortsAreTreatedAsMissing()
    {
        DiscoveredHost host = Discovery::parseReply("{\"service\":\"strmqt\",\"remotePort\":70000,\"sunshinePort\":0}",
                                                    "10.0.0.8");
        QCOMPARE(host.remotePort, 8338);
        QVERIFY(!host.canStream());

        host = Discovery::parseReply("{\"service\":\"strmqt\",\"remotePort\":8338.5,\"sunshinePort\":\"not a port\"}",
                                     "10.0.0.8");
        QCOMPARE(host.remotePort, 8338);
        QVERIFY(!host.canStream());

        host = Discovery::parseReply("{\"service\":\"strmqt\",\"sunshinePort\":\"48989\"}", "10.0.0.8");
        QCOMPARE(host.sunshinePort, 48989);
    }

    void aBadFingerprintIsDroppedNotTrusted()
    {
        QVERIFY(Discovery::parseReply("{\"service\":\"strmqt\",\"fingerprint\":\"AB:CD\"}", "1.2.3.4").fingerprint.isEmpty());
        QVERIFY(Discovery::parseReply("{\"service\":\"strmqt\",\"fingerprint\":\"" + QString(kFpDisplay).replace('A', 'Z').toUtf8()
                                      + "\"}", "1.2.3.4").fingerprint.isEmpty());
        QVERIFY(Discovery::parseReply("{\"service\":\"strmqt\",\"fingerprint\":12}", "1.2.3.4").fingerprint.isEmpty());
        QCOMPARE(CertPin::normalize(kFpHex.toUpper()), kFpHex);
        QCOMPARE(CertPin::display(kFpHex), kFpDisplay);
    }

    void controlCharactersInTheNameAreFlattened()
    {
        DiscoveredHost host = Discovery::parseReply("{\"service\":\"strmqt\",\"name\":\"  two\\nlines\\t \"}", "1.2.3.4");
        QCOMPARE(host.name, QString("two lines"));
    }

    void rejectsGarbage()
    {
        const QList<QByteArray> garbage{
            "",
            "STRMQT-DISCOVER 1",
            "hello",
            "[]",
            "[{\"service\":\"strmqt\"}]",
            "{\"service\":\"strmqt\"",
            "{\"service\":\"strmqt\"} trailing",
            "{\"service\":\"sunshine\",\"sunshinePort\":47989}",
            "{\"name\":\"no service\",\"sunshinePort\":48989}",
            "{\"service\":\"strmqt\",\"version\":0}",
            "{\"service\":strmqt}",
            "{\"service\":\"strmqt\",}",
            "{\"service\":\"str\\qmqt\"}",
            "{\"service\":\"strmqt\",\"x\":\"\\u12\"}",
            QByteArray("\x00\x01\x02", 3),
            QByteArray("\xff\xfe{}", 4),
        };
        for (const QByteArray& text : garbage) {
            QVERIFY2(Discovery::parseReply(text, "1.2.3.4").isNull(), text.constData());
        }
        QVERIFY(Discovery::parseReply(kGood, "").isNull());
    }

    void deduplicatesByAddressKeepingTheLatestReply()
    {
        QList<DiscoveredHost> hosts;
        auto make = [](QString address, QString name, int sunshine) {
            DiscoveredHost h;
            h.address = address;
            h.name = name;
            h.remotePort = 8338;
            h.sunshinePort = sunshine;
            return h;
        };
        Discovery::merge(hosts, make("10.0.0.1", "a", 48989));
        Discovery::merge(hosts, make("10.0.0.2", "b", 48989));
        Discovery::merge(hosts, make("10.0.0.1", "a renamed", 49000));
        Discovery::merge(hosts, DiscoveredHost());
        QCOMPARE(hosts.size(), 2);
        QCOMPARE(hosts[0].name, QString("a renamed"));
        QCOMPARE(hosts[0].sunshinePort, 49000);
        QCOMPARE(hosts[1].name, QString("b"));
    }

    // The whole exchange over loopback, against a stand-in host on a port of its own.
    void scanSendsTheProbeAndCollectsDeduplicatedReplies()
    {
        std::atomic<int> probes{0};
        std::atomic<bool> stop{false};
        std::atomic<quint16> port{0};
        QByteArray payload;
        std::mutex payloadMutex;
        std::thread responder([&]() {
            QUdpSocket host;
            host.bind(QHostAddress::LocalHost, 0);
            port = host.localPort();
            while (!stop) {
                if (!host.waitForReadyRead(20)) {
                    continue;
                }
                while (host.hasPendingDatagrams()) {
                    QByteArray data(int(host.pendingDatagramSize()), Qt::Uninitialized);
                    QHostAddress from;
                    quint16 fromPort = 0;
                    host.readDatagram(data.data(), data.size(), &from, &fromPort);
                    probes++;
                    {
                        std::lock_guard<std::mutex> lock(payloadMutex);
                        payload = data;
                    }
                    // Answer each probe, so the scanner sees the same host three times.
                    host.writeDatagram(kGood, from, fromPort);
                    host.writeDatagram("not json", from, fromPort);
                }
            }
        });
        WAIT_FOR(port != 0, 2000);

        QElapsedTimer timer;
        timer.start();
        bool ok = false;
        QList<DiscoveredHost> hosts = Discovery::scan({QHostAddress::LocalHost}, port, 3, 100, 600, &ok);
        qint64 took = timer.elapsed();
        stop = true;
        responder.join();

        QVERIFY(ok);
        QCOMPARE(probes.load(), 3);
        QCOMPARE(payload, QByteArray("STRMQT-DISCOVER 1"));
        QCOMPARE(hosts.size(), 1);
        QCOMPARE(hosts[0].address, QString("127.0.0.1"));
        QCOMPARE(hosts[0].name, QString("cachyos-minipc"));
        QVERIFY2(took >= 550 && took < 1500, qPrintable(QString::number(took)));
    }

    void broadcastTargetsAlwaysIncludeTheLimitedBroadcast()
    {
        QList<QHostAddress> targets = Discovery::broadcastTargets();
        QVERIFY(!targets.isEmpty());
        QCOMPARE(targets.first(), QHostAddress(QHostAddress::Broadcast));
    }
};

int runDiscoveryTests(int argc, char** argv)
{
    DiscoveryTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_discovery.moc"
