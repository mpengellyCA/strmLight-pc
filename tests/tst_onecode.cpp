#include "certpin.h"
#include "fakestrmqt.h"
#include "onecodepairing.h"
#include "testutil.h"

#include <condition_variable>
#include <mutex>

using namespace StrmQt;

namespace {

const QString kCode = "5309";
const QString kSunshine = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
const QString kOtherSunshine = QString(64, 'e');

// Sunshine as Moonlight's pairing sees it: a request waits until a PIN is
// entered on the host, then is paired for the right one.
class FakeSunshine : public StreamPairer
{
public:
    std::mutex mutex;
    std::condition_variable entered;
    QString enteredPin;
    QString certFingerprint = kSunshine;
    std::atomic<int> attempts{0};
    std::atomic<bool> unreachable{false};

    void enter(const QString& pin)
    {
        std::lock_guard<std::mutex> lock(mutex);
        enteredPin = pin;
        entered.notify_all();
    }

    Outcome pair(const QString&, int, const QString& pin) override
    {
        attempts++;
        if (unreachable) {
            return Outcome::of(Result::Unreachable, "no answer");
        }
        std::unique_lock<std::mutex> lock(mutex);
        if (!entered.wait_for(lock, std::chrono::seconds(5), [this]() { return !enteredPin.isEmpty(); })) {
            return Outcome::of(Result::Refused, "timed out");
        }
        QString typed = enteredPin;
        enteredPin.clear();
        if (typed != pin) {
            return Outcome::of(Result::WrongPin);
        }
        Outcome outcome;
        outcome.result = Result::Paired;
        outcome.uuid = "UUID-1";
        outcome.name = "cachyos";
        outcome.certFingerprint = certFingerprint;
        return outcome;
    }
};

struct Seen
{
    std::mutex mutex;
    QList<OneCodePairing::StreamState> stream;
    QList<OneCodePairing::RemoteState> remote;
    std::optional<OneCodePairing::Result> done;
    std::optional<OneCodePairing::RemoteState> stopped;

    bool isDone()
    {
        std::lock_guard<std::mutex> lock(mutex);
        return done.has_value();
    }
    bool hasStopped()
    {
        std::lock_guard<std::mutex> lock(mutex);
        return stopped.has_value();
    }
    bool sawRemote(OneCodePairing::RemoteState state)
    {
        std::lock_guard<std::mutex> lock(mutex);
        return remote.contains(state);
    }
    bool sawStream(OneCodePairing::StreamState state)
    {
        std::lock_guard<std::mutex> lock(mutex);
        return stream.contains(state);
    }
};

}

class OneCodeTest : public QObject
{
    Q_OBJECT

    TestIdentity m_Identity;
    std::unique_ptr<FakeStrmQt> m_Server;
    std::shared_ptr<FakeSunshine> m_Sunshine;
    std::shared_ptr<Seen> m_Seen;
    std::unique_ptr<OneCodePairing> m_Pairing;

    void start(QString announced = QString(), QString knownToken = QString(), QString knownFingerprint = QString())
    {
        OneCodePairing::Target target;
        target.host = "127.0.0.1";
        target.remotePort = m_Server->port();
        target.sunshinePort = 8335;
        target.announcedFingerprint = announced;
        target.knownToken = knownToken;
        target.knownFingerprint = knownFingerprint;

        std::shared_ptr<Seen> seen = m_Seen;
        OneCodePairing::Listener listener;
        listener.onStream = [seen](OneCodePairing::StreamState s, const QString&) {
            std::lock_guard<std::mutex> lock(seen->mutex);
            seen->stream.append(s);
        };
        listener.onRemote = [seen](OneCodePairing::RemoteState s) {
            std::lock_guard<std::mutex> lock(seen->mutex);
            seen->remote.append(s);
        };
        listener.onDone = [seen](const OneCodePairing::Result& r) {
            std::lock_guard<std::mutex> lock(seen->mutex);
            seen->done = r;
        };
        listener.onStopped = [seen](OneCodePairing::RemoteState why) {
            std::lock_guard<std::mutex> lock(seen->mutex);
            seen->stopped = why;
        };
        OneCodePairing::Intervals fast;
        fast.streamRetryMs = 100;
        fast.wrongPinRetryMs = 50;
        fast.waitingAfterMs = 100;
        fast.remoteRetryMs = 100;
        fast.pairPollMs = 100;
        fast.pairLockoutMs = 300;
        m_Pairing = std::make_unique<OneCodePairing>(target, kCode, "Desk", m_Sunshine, listener, fast);
        m_Pairing->start();
    }

    // What StrmQt does when the code is typed into it: arms its remote and
    // enters the code into its Sunshine.
    void typeIntoStrmQt(const QString& code)
    {
        m_Server->typeCode(code);
        m_Sunshine->enter(code);
    }

private slots:
    void initTestCase() { m_Identity = TestIdentity::make(); }

    void init()
    {
        m_Server = std::make_unique<FakeStrmQt>(m_Identity);
        m_Sunshine = std::make_shared<FakeSunshine>();
        m_Seen = std::make_shared<Seen>();
    }

    void cleanup()
    {
        m_Sunshine->enter("0000"); // releases a request still waiting
        m_Pairing.reset();
        m_Server.reset();
    }

    void oneCodePairsBothHalves()
    {
        m_Server->setSunshineFingerprint(kSunshine);
        start(CertPin::fingerprint(m_Identity.cert));
        WAIT_FOR(m_Seen->sawStream(OneCodePairing::StreamState::Waiting), 3000);
        WAIT_FOR(m_Seen->sawRemote(OneCodePairing::RemoteState::Waiting), 3000);
        typeIntoStrmQt(kCode);
        WAIT_FOR(m_Seen->isDone(), 5000);
        OneCodePairing::Result result = *m_Seen->done;
        QCOMPARE(result.computerUuid, QString("UUID-1"));
        QVERIFY(!result.token.isEmpty());
        QCOMPARE(result.fingerprint, CertPin::fingerprint(m_Identity.cert));
        QCOMPARE(result.sunshineFingerprint, kSunshine);
    }

    void aSunshineStrmQtDoesNotVouchForStopsPairing()
    {
        m_Server->setSunshineFingerprint(kSunshine);
        m_Sunshine->certFingerprint = kOtherSunshine;
        start();
        WAIT_FOR(m_Seen->sawRemote(OneCodePairing::RemoteState::Waiting), 3000);
        typeIntoStrmQt(kCode);
        WAIT_FOR(m_Seen->hasStopped(), 5000);
        QCOMPARE(*m_Seen->stopped, OneCodePairing::RemoteState::SunshineNotStrmQt);
        QVERIFY(!m_Seen->isDone());
    }

    void aStrmQtThatDoesNotVouchStopsPairing()
    {
        m_Server->noVouching = true;
        start();
        WAIT_FOR(m_Seen->sawRemote(OneCodePairing::RemoteState::Waiting), 3000);
        typeIntoStrmQt(kCode);
        WAIT_FOR(m_Seen->hasStopped(), 5000);
        QCOMPARE(*m_Seen->stopped, OneCodePairing::RemoteState::SunshineUnvouched);
    }

    void aCertificateOtherThanTheAnnouncedOneStops()
    {
        start(QString(64, 'c'));
        WAIT_FOR(m_Seen->hasStopped(), 5000);
        QCOMPARE(*m_Seen->stopped, OneCodePairing::RemoteState::CertNotAnnounced);
        QCOMPARE(m_Server->requests.load(), 0);
    }

    void aWrongPinOnSunshineIsRetriedWithTheSameCode()
    {
        m_Server->setSunshineFingerprint(kSunshine);
        start();
        WAIT_FOR(m_Seen->sawStream(OneCodePairing::StreamState::Waiting), 3000);
        m_Sunshine->enter("1111");
        WAIT_FOR(m_Seen->sawStream(OneCodePairing::StreamState::WrongPin), 3000);
        typeIntoStrmQt(kCode);
        WAIT_FOR(m_Seen->isDone(), 5000);
        QVERIFY(m_Sunshine->attempts.load() >= 2);
    }

    void anUnreachableSunshineKeepsTrying()
    {
        m_Sunshine->unreachable = true;
        start();
        WAIT_FOR(m_Sunshine->attempts.load() >= 3, 3000);
        QVERIFY(m_Seen->sawStream(OneCodePairing::StreamState::Unreachable));
        QVERIFY(!m_Seen->hasStopped());
    }

    void aHeldTokenStrmQtStillKnowsNeedsNoCode()
    {
        m_Server->setSunshineFingerprint(kSunshine);
        QString token = m_Server->pairDevice();
        start(QString(), token, CertPin::fingerprint(m_Identity.cert));
        WAIT_FOR(m_Seen->sawRemote(OneCodePairing::RemoteState::Paired), 3000);
        QCOMPARE(m_Server->pairPosts.load(), 0);
        m_Sunshine->enter(kCode);
        WAIT_FOR(m_Seen->isDone(), 5000);
        QCOMPARE(m_Seen->done->token, token);
    }

    void stoppingSendsNothingMore()
    {
        start();
        WAIT_FOR(m_Seen->sawRemote(OneCodePairing::RemoteState::Waiting), 3000);
        m_Pairing->stop();
        QThread::msleep(150);
        int posts = m_Server->pairPosts.load();
        QThread::msleep(400);
        QCOMPARE(m_Server->pairPosts.load(), posts);
    }
};

int runOneCodeTests(int argc, char** argv)
{
    OneCodeTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_onecode.moc"
