#include "clockestimate.h"
#include "fakestrmqt.h"
#include "hostclock.h"
#include "monotonic.h"
#include "strmqtclient.h"
#include "timepacket.h"
#include "timeresponder.h"
#include "testutil.h"

#include <QHostAddress>
#include <QTest>
#include <QUdpSocket>

#include <cmath>

using namespace StrmQt;

namespace {

constexpr qint64 MS = 1'000'000LL;

// java.util.Random, so the exchanges are the Android tests' own.
class JavaRandom
{
public:
    explicit JavaRandom(qint64 seed) : m_Seed((quint64(seed) ^ 0x5DEECE66DULL) & kMask) {}

    int nextInt(int bound) // bound a power of two, as the tests use
    {
        return int((qint64(bound) * qint64(next(31))) >> 31);
    }

    double nextDouble() { return double((qint64(next(26)) << 27) + next(27)) * 0x1.0p-53; }

private:
    static constexpr quint64 kMask = (1ULL << 48) - 1;

    int next(int bits)
    {
        m_Seed = (m_Seed * 0x5DEECE66DULL + 0xBULL) & kMask;
        return int(qint64(m_Seed) >> (48 - bits));
    }

    quint64 m_Seed;
};

qint64 jround(double x)
{
    return qint64(std::floor(x + 0.5));
}

// Another clock, `offset` ahead and running `ppm` fast, reached over a network.
struct Other
{
    qint64 offset;
    double ppm;
    JavaRandom random{42};

    Other(qint64 offset, double ppm) : offset(offset), ppm(ppm) {}

    qint64 read(qint64 local) const { return local + offset + jround(local * ppm / 1e6); }

    // One exchange at `local`: each way takes `base` plus a queue now and then.
    bool exchange(ClockEstimate& estimate, qint64 local, qint64 base, qint64 queue)
    {
        qint64 up = base + (random.nextInt(4) == 0 ? qint64(random.nextDouble() * queue) : 0);
        qint64 down = base + (random.nextInt(4) == 0 ? qint64(random.nextDouble() * queue) : 0);
        qint64 t1 = local;
        qint64 t2 = read(t1 + up);
        qint64 t3 = t2 + 50'000; // the answerer's own turnaround
        qint64 t4 = t1 + up + 50'000 + down;
        return estimate.add(t1, t2, t3, t4, 7);
    }
};

}

// The host's clock over UDP 8339 and this player's own answers, ported from
// ClockEstimateTest.java and TimeExchangeTest.java under the same names.
class ClockTest : public QObject
{
    Q_OBJECT

private slots:
    // --- ClockEstimate ---

    void nothingIsGuessedFromTooFewExchanges()
    {
        ClockEstimate estimate;
        Other other(5000 * MS, 0);
        for (int i = 0; i < ClockEstimate::kMinSamples - 1; i++) {
            QVERIFY(other.exchange(estimate, i * 250 * MS, MS, 0));
        }
        QVERIFY(!estimate.estimate());
    }

    void theQueuedExchangesAreNotBelieved()
    {
        ClockEstimate estimate;
        // 3 ms of queueing in either direction, one exchange in four.
        Other other(123'456'789'000LL, 0);
        for (int i = 0; i < 100; i++) {
            QVERIFY(other.exchange(estimate, 1'000'000 * MS + i * 250 * MS, MS, 3 * MS));
        }
        auto result = estimate.estimate();
        QVERIFY(result);
        qint64 now = 1'000'000 * MS + 100 * 250 * MS;
        qint64 error = qAbs(result->at(now) - other.read(now));
        QVERIFY2(error < 20'000, qPrintable(QString("off by %1 ns").arg(error)));
        // The answerer's turnaround is not delay.
        QCOMPARE(result->minDelayNs, 2 * MS);
    }

    void aClockThatRunsFastIsFollowed()
    {
        ClockEstimate estimate;
        // 50 ppm is 3 ms a minute: an average over the window would be ms out.
        Other other(-42 * MS, 50);
        qint64 start = 5'000'000 * MS;
        for (int i = 0; i < ClockEstimate::kWindow; i++) {
            QVERIFY(other.exchange(estimate, start + i * 250 * MS, MS, 3 * MS));
        }
        auto result = estimate.estimate();
        QVERIFY(result);
        QVERIFY2(std::abs(result->skewPpm - 50) <= 2, qPrintable(QString::number(result->skewPpm)));
        qint64 later = start + ClockEstimate::kWindow * 250 * MS + 1000 * MS;
        qint64 error = qAbs(result->at(later) - other.read(later));
        QVERIFY2(error < 100'000, qPrintable(QString("off by %1 ns").arg(error)));
    }

    void aClockThatStartsOverIsLearntAgain()
    {
        ClockEstimate estimate;
        Other before(10'000 * MS, 0);
        for (int i = 0; i < 50; i++) {
            QVERIFY(before.exchange(estimate, i * 250 * MS, MS, 0));
        }
        // The host restarted: another clockId, another timeline.
        qint64 t = 50 * 250 * MS;
        QVERIFY(estimate.add(t, 5, 6, t + 2 * MS, 8));
        QVERIFY2(!estimate.estimate(), "one exchange of the new clock is not enough");
    }

    void anExchangeThatMakesNoSenseIsRefused()
    {
        ClockEstimate estimate;
        QVERIFY2(!estimate.add(100, 10, 20, 50, 1), "answered before it was asked");
        QVERIFY2(!estimate.add(0, 30, 20, 100, 1), "sent before it was received");
        QVERIFY2(!estimate.add(0, 0, 200, 100, 1), "took longer there than the whole trip");
    }

    void localAtUndoesAt()
    {
        ClockEstimate::Result r{5000 * MS, 1'000'000 * MS, 37.5, MS, 10'000, 100};
        for (qint64 local : {qint64(0), 1'000'000 * MS, 3'600'000 * MS, -50 * MS}) {
            QCOMPARE(r.localAt(r.at(local)), local);
        }
    }

    void theOtherClocksIdIsKnownOnceThereIsAnEstimate()
    {
        ClockEstimate estimate;
        Other other(5000 * MS, 0);
        QVERIFY(!estimate.clockId());
        for (int i = 0; i < ClockEstimate::kMinSamples - 1; i++) {
            other.exchange(estimate, i * 250 * MS, MS, 0);
        }
        QVERIFY(!estimate.clockId());
        other.exchange(estimate, 10'000 * MS, MS, 0);
        QCOMPARE(estimate.clockId().value_or(-1), 7LL);
        // A clock that started over is not known again until it has an estimate of its own.
        QVERIFY(estimate.add(20'000 * MS, 25'000 * MS, 25'000 * MS, 20'001 * MS, 9));
        QVERIFY(!estimate.clockId());
    }

    // --- The exchange (TimeExchangeTest) ---

    void aRequestIsStrmQtsFortyEightBytes()
    {
        QByteArray expected = QByteArray::fromHex("5354515401010000" "00000007" "00000000" "0000000000003039")
                              + QByteArray(24, '\0');
        QCOMPARE(TimePacket::request(7, 12345), expected);
    }

    void aReplyEchoesTheRequestAndAddsItsTimes()
    {
        auto request = TimePacket::parse(TimePacket::request(9, 111));
        QVERIFY(request);
        QByteArray bytes = TimePacket::reply(*request, 222, 333, 444);
        QCOMPARE(bytes.size(), TimePacket::kSize);
        auto reply = TimePacket::parse(bytes);
        QVERIFY(reply);
        QVERIFY(reply->isReply);
        QCOMPARE(reply->sequence, 9u);
        QCOMPARE(reply->t1, 111);
        QCOMPARE(reply->t2, 222);
        QCOMPARE(reply->t3, 333);
        QCOMPARE(reply->clockId, 444);
    }

    void anythingElseIsNotAPacket()
    {
        QByteArray good = TimePacket::request(1, 2);
        QVERIFY(!TimePacket::parse(good.left(47)));
        QVERIFY(!TimePacket::parse(QByteArray(49, '\0')));
        QByteArray magic = good;
        magic[0] = 'X';
        QVERIFY(!TimePacket::parse(magic));
        QByteArray version = good;
        version[4] = 2;
        QVERIFY(!TimePacket::parse(version));
        QByteArray kind = good;
        kind[5] = 3;
        QVERIFY(!TimePacket::parse(kind));
    }

    void theTimePortIsReadFromStrmQtsAnswer()
    {
        QCOMPARE(StrmQtClient::timePort("{\"sunshineFingerprint\":\"ab\",\"timePort\":8339}"), 8339);
        QCOMPARE(StrmQtClient::timePort("{\"sunshineFingerprint\":\"ab\"}"), 0);
        QCOMPARE(StrmQtClient::timePort("{\"timePort\":70000}"), 0);
        QCOMPARE(StrmQtClient::timePort("not json"), 0);
        QCOMPARE(StrmQtClient::timePort(QByteArray()), 0);
    }

    void onlyThisNetworkIsAnswered()
    {
        QVERIFY(TimeResponder::isNearby(QHostAddress("192.168.2.158")));
        QVERIFY(TimeResponder::isNearby(QHostAddress("10.0.0.7")));
        QVERIFY(TimeResponder::isNearby(QHostAddress("169.254.1.1")));
        QVERIFY(TimeResponder::isNearby(QHostAddress::LocalHost));
        QVERIFY(!TimeResponder::isNearby(QHostAddress("8.8.8.8")));
    }

    void aFarSenderIsNotAnswered()
    {
        for (const char* far : {"8.8.8.8", "2001:4860::1", "172.32.0.1", "100.64.0.1"}) {
            QVERIFY2(!TimeResponder::isNearby(QHostAddress(far)), far);
        }
        for (const char* near : {"127.0.0.1", "192.168.1.5", "10.0.0.1", "172.16.0.1", "fe80::1", "fd00::1", "::1",
                                 "::ffff:192.168.1.5"}) {
            QVERIFY2(TimeResponder::isNearby(QHostAddress(near)), near);
        }
    }

    void aClockThatIsNotThereYetIsAskedAgain()
    {
        // Nothing listens on the port at first, as while a host restarts.
        quint16 port;
        {
            TimeResponder placeholder(0);
            QVERIFY(placeholder.start());
            port = placeholder.port();
            placeholder.stop();
        }
        HostClock clock("127.0.0.1", port);
        clock.start();
        QThread::msleep(500);
        TimeResponder responder(port);
        QVERIFY(responder.start());
        WAIT_FOR(clock.estimate().has_value(), 5000);
        clock.stop();
        responder.stop();
    }

    void aTvFollowsAnotherTvsClock()
    {
        // Both on this machine's clock: the offset is the error.
        TimeResponder responder(0);
        QVERIFY(responder.start());
        HostClock clock("127.0.0.1", responder.port());
        clock.start();
        WAIT_FOR(clock.estimate().has_value(), 5000);
        auto result = clock.estimate();
        qint64 now = nowNs();
        qint64 error = qAbs(result->at(now) - now);
        QVERIFY2(error < 1'000'000, qPrintable(QString("off by %1 ns").arg(error)));
        QVERIFY(result->minDelayNs < 5'000'000);
        QCOMPARE(clock.clockId().value_or(0), TimeResponder::clockId());
        clock.stop();
        responder.stop();
    }

    // --- Beyond the Android tests ---

    // Only the clock asked answers: a reply from any other address or port,
    // even with the right sequence, is not taken (Java's connected socket).
    void aReplyFromAnotherSocketIsNotTaken()
    {
        QUdpSocket asked;
        QVERIFY(asked.bind(QHostAddress::LocalHost, 0));
        QUdpSocket stranger;
        QVERIFY(stranger.bind(QHostAddress::LocalHost, 0));
        HostClock clock("127.0.0.1", asked.localPort());
        clock.start();
        // Requests reach `asked`; the stranger answers each of them.
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < 1500) {
            if (!asked.waitForReadyRead(50)) {
                continue;
            }
            while (asked.hasPendingDatagrams()) {
                QByteArray data(int(asked.pendingDatagramSize()), '\0');
                QHostAddress from;
                quint16 fromPort = 0;
                asked.readDatagram(data.data(), data.size(), &from, &fromPort);
                auto request = TimePacket::parse(data);
                if (request) {
                    qint64 t = nowNs();
                    stranger.writeDatagram(TimePacket::reply(*request, t, t, 99), from, fromPort);
                }
            }
        }
        QVERIFY(!clock.estimate());
        QVERIFY(!clock.clockId());
        clock.stop();
    }

    // Starting and stopping again and again must not touch freed state.
    void aResponderStartsAndStopsCleanly()
    {
        for (int i = 0; i < 40; i++) {
            TimeResponder responder(0);
            QVERIFY(responder.start());
            QVERIFY(responder.port() != 0);
        }
        TimeResponder taken(0);
        QVERIFY(taken.start());
        TimeResponder clash(taken.port());
        QVERIFY(!clash.start());
    }

    void theHostClockFindsTheFakeHostsOffset()
    {
        TestIdentity identity = TestIdentity::make("StrmQt");
        FakeStrmQt server(identity);
        quint16 port = server.startTimeService(5'000'000'000LL);
        QVERIFY(port != 0);
        HostClock clock("127.0.0.1", port);
        clock.start();
        WAIT_FOR(clock.hostNow().has_value(), 3000);
        qint64 error = qAbs(*clock.hostNow() - (nowNs() + 5'000'000'000LL));
        QVERIFY2(error < 2 * MS, qPrintable(QString("off by %1 ns").arg(error)));
        QVERIFY2(clock.describe().startsWith("StrmQt clock: ±"), qPrintable(clock.describe()));
        clock.stop();
    }

    void aFloodIsRationed()
    {
        TimeResponder responder(0);
        QVERIFY(responder.start());
        QUdpSocket socket;
        QVERIFY(socket.bind(QHostAddress::LocalHost, 0));
        QElapsedTimer timer;
        timer.start();
        // 300 requests well inside one second of the responder's clock.
        for (quint32 i = 0; i < 300; i++) {
            socket.writeDatagram(TimePacket::request(i, 0), QHostAddress::LocalHost, responder.port());
        }
        QVERIFY(timer.elapsed() < 500);
        int replies = 0;
        while (socket.waitForReadyRead(300)) {
            while (socket.hasPendingDatagrams()) {
                QByteArray data(int(socket.pendingDatagramSize()), '\0');
                socket.readDatagram(data.data(), data.size());
                replies += TimePacket::parse(data).has_value();
            }
        }
        // The second may turn over mid-flood: two seconds' worth at most.
        QVERIFY2(replies > 0 && replies <= 200, qPrintable(QString::number(replies)));
        responder.stop();
    }

    void theResponderAnswersLikeTheHost()
    {
        TimeResponder responder(0);
        QVERIFY(responder.start());
        QUdpSocket socket;
        QVERIFY(socket.bind(QHostAddress::LocalHost, 0));
        // A reply, a short request and a long one get nothing; a request is answered.
        auto asked = TimePacket::parse(TimePacket::request(77, 1234));
        socket.writeDatagram(TimePacket::reply(*asked, 1, 2, 3), QHostAddress::LocalHost, responder.port());
        socket.writeDatagram(TimePacket::request(1, 1).left(40), QHostAddress::LocalHost, responder.port());
        socket.writeDatagram(TimePacket::request(1, 1) + "x", QHostAddress::LocalHost, responder.port());
        socket.writeDatagram(TimePacket::request(77, 1234), QHostAddress::LocalHost, responder.port());
        QVERIFY(socket.waitForReadyRead(1000));
        QByteArray data(int(socket.pendingDatagramSize()), '\0');
        socket.readDatagram(data.data(), data.size());
        auto reply = TimePacket::parse(data);
        QVERIFY(reply);
        QVERIFY(reply->isReply);
        QCOMPARE(reply->sequence, 77u);
        QCOMPARE(reply->t1, 1234);
        QVERIFY(reply->t2 <= reply->t3);
        QCOMPARE(reply->clockId, TimeResponder::clockId());
        QVERIFY(!socket.waitForReadyRead(300));
        responder.stop();
    }
};

int runClockTests(int argc, char** argv)
{
    ClockTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_clock.moc"
