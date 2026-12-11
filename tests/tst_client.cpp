#include "certpin.h"
#include "fakestrmqt.h"
#include "pinnedhttp.h"
#include "strmqtclient.h"
#include "testutil.h"

#include <QTcpServer>

#include <atomic>
#include <memory>
#include <mutex>

using namespace StrmQt;

namespace {
const QString kCode = "4821";
const QString kName = QString::fromUtf8("Mike’s desktop");
const QString kSunshine = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
constexpr int kPollMs = 100;
}

class ClientTest : public QObject
{
    Q_OBJECT

    TestIdentity m_Identity;
    TestIdentity m_Other;
    std::unique_ptr<FakeStrmQt> m_Server;
    std::unique_ptr<StrmQtClient> m_Client;

    struct Seen
    {
        std::mutex mutex;
        QList<StrmQtClient::State> states;
        QList<StrmQtClient::Pairing> pairing;
        std::atomic<bool> paired{false};
        QString token;
        QString sunshine;

        StrmQtClient::State state()
        {
            std::lock_guard<std::mutex> lock(mutex);
            return states.isEmpty() ? StrmQtClient::State::Connecting : states.last();
        }
        std::optional<StrmQtClient::Pairing> lastPairing()
        {
            std::lock_guard<std::mutex> lock(mutex);
            return pairing.isEmpty() ? std::nullopt : std::optional<StrmQtClient::Pairing>(pairing.last());
        }
    };
    std::shared_ptr<Seen> m_Seen;

    QString fingerprint() { return CertPin::fetch("127.0.0.1", m_Server->port(), 2000); }

    StrmQtClient& connect(const QString& token, QString pin = QString())
    {
        if (pin.isEmpty()) {
            pin = fingerprint();
        }
        std::shared_ptr<Seen> seen = m_Seen;
        m_Client = std::make_unique<StrmQtClient>("127.0.0.1", m_Server->port(), pin, token,
                                                  [seen](StrmQtClient::State s) {
                                                      std::lock_guard<std::mutex> lock(seen->mutex);
                                                      seen->states.append(s);
                                                  });
        m_Client->setPairIntervals(kPollMs, kPollMs * 3);
        return *m_Client;
    }

    void startPairing(const QString& code)
    {
        std::shared_ptr<Seen> seen = m_Seen;
        StrmQtClient::PairingListener listener;
        listener.onPairing = [seen](StrmQtClient::Pairing p) {
            std::lock_guard<std::mutex> lock(seen->mutex);
            seen->pairing.append(p);
        };
        listener.onPaired = [seen](const QString& token, const QString& sunshine) {
            {
                std::lock_guard<std::mutex> lock(seen->mutex);
                seen->token = token;
                seen->sunshine = sunshine;
            }
            seen->paired = true;
        };
        m_Client->startPairing(code, kName, listener);
    }

    void connectPaired()
    {
        connect(m_Server->pairDevice()).start();
        WAIT_FOR(m_Seen->state() == StrmQtClient::State::Up, 5000);
    }

private slots:
    void initTestCase()
    {
        m_Identity = TestIdentity::make();
        m_Other = TestIdentity::make();
    }

    void init()
    {
        m_Server = std::make_unique<FakeStrmQt>(m_Identity);
        QVERIFY(m_Server->port() != 0);
        m_Seen = std::make_shared<Seen>();
    }

    void cleanup()
    {
        m_Client.reset();
        m_Server.reset();
    }

    void pairingReadsTheCertificateTheServerPresents()
    {
        QCOMPARE(fingerprint(), CertPin::fingerprint(m_Identity.cert));
        QCOMPARE(m_Server->requests.load(), 0);
    }

    void pollsUntilTheCodeIsTypedInThenKeepsTheToken()
    {
        connect(QString());
        startPairing(kCode);
        WAIT_FOR(m_Seen->lastPairing() == StrmQtClient::Pairing::Waiting, 3000);
        QThread::msleep(kPollMs * 3);
        QVERIFY(m_Server->pairPosts.load() >= 2);
        QVERIFY(!m_Seen->paired);
        m_Server->typeCode(kCode);
        WAIT_FOR(m_Seen->paired, 3000);
        QVERIFY(!m_Seen->token.isEmpty());
        QVERIFY(m_Server->pairNames().contains(kName));
        QCOMPARE(m_Server->pairBodies().last(), QString("{\"pin\":\"4821\"}"));

        // The token works for presses.
        m_Client->send("nav.up", false);
        WAIT_FOR(m_Server->actions() == QStringList{"nav.up"}, 3000);
    }

    void aWrongCodeKeepsTheSameCodeAndKeepsPolling()
    {
        connect(QString());
        startPairing(kCode);
        m_Server->typeCode("1111");
        WAIT_FOR(m_Seen->lastPairing() == StrmQtClient::Pairing::WrongCode, 3000);
        m_Server->typeCode(kCode);
        WAIT_FOR(m_Seen->paired, 3000);
        for (const QString& body : m_Server->pairBodies()) {
            QCOMPARE(body, QString("{\"pin\":\"4821\"}"));
        }
    }

    void waitsOutA429()
    {
        m_Server->lockedOut = true;
        m_Server->typeCode("1111");
        connect(QString());
        startPairing(kCode);
        WAIT_FOR(m_Seen->lastPairing() == StrmQtClient::Pairing::LockedOut, 3000);
        int posts = m_Server->pairPosts.load();
        QThread::msleep(kPollMs * 2);
        QCOMPARE(m_Server->pairPosts.load(), posts);
    }

    void theRealIntervalsAreTheOnesStrmQtExpects()
    {
        QCOMPARE(StrmQtClient::kPairPollMs, 2000);
        QCOMPARE(StrmQtClient::kPairLockoutMs, 30000);
        QCOMPARE(StrmQtClient::kKeepAliveMs, 20000);
        QCOMPARE(StrmQtClient::kMaxActionAgeMs, 700);
    }

    void withPairingOffNoCodeIsNeeded()
    {
        m_Server->requirePin = false;
        connect(QString());
        startPairing(kCode);
        WAIT_FOR(m_Seen->paired, 3000);
        QVERIFY(m_Seen->token.isEmpty());
        QCOMPARE(m_Server->pairPosts.load(), 0);
    }

    void aTokenStillGoodNeedsNoCode()
    {
        QString token = m_Server->pairDevice();
        connect(token);
        startPairing(kCode);
        WAIT_FOR(m_Seen->paired, 3000);
        QCOMPARE(m_Seen->token, token);
        QVERIFY(m_Seen->sunshine.isEmpty());
        QCOMPARE(m_Server->pairPosts.load(), 0);
    }

    void aTokenNoLongerGoodPairsByCode()
    {
        connect("stale-token");
        startPairing(kCode);
        WAIT_FOR(m_Seen->lastPairing() == StrmQtClient::Pairing::Waiting, 3000);
        m_Server->typeCode(kCode);
        WAIT_FOR(m_Seen->paired, 3000);
        QVERIFY(m_Seen->token != "stale-token");
    }

    void anOlderStrmQtIsReportedNotGuessedAt()
    {
        m_Server->oldStrmQt = true;
        connect(QString());
        startPairing(kCode);
        WAIT_FOR(m_Seen->lastPairing() == StrmQtClient::Pairing::Unsupported, 3000);
        QCOMPARE(m_Server->pairPosts.load(), 0);
    }

    void aRemovedDeviceIsUnpairedAndStopsSending()
    {
        connectPaired();
        m_Server->removeAllTokens();
        m_Client->send("nav.up", false);
        WAIT_FOR(m_Seen->state() == StrmQtClient::State::Unpaired, 3000);
        int posts = m_Server->actionPosts.load();
        m_Client->send("nav.down", false);
        QThread::msleep(200);
        QCOMPARE(m_Server->actionPosts.load(), posts);
    }

    void aTokenRemovedWhileAwayIsFoundAtStart()
    {
        connect("unknown").start();
        WAIT_FOR(m_Seen->state() == StrmQtClient::State::Unpaired, 3000);
    }

    void sendsButtonsInOrder()
    {
        connectPaired();
        QStringList sent{"nav.up", "nav.down", "nav.left", "nav.right", "nav.select", "player.togglePause"};
        for (const QString& action : sent) {
            m_Client->send(action, false);
        }
        WAIT_FOR(m_Server->actions() == sent, 3000);
        WAIT_FOR(m_Client->pending() == 0, 3000);
    }

    void staysPairedAndRecoversByItselfAfterStrmQtRestarts()
    {
        connectPaired();
        quint16 port = m_Server->port();
        FakeStrmQt::Tokens tokens = m_Server->tokens();
        m_Server.reset();
        m_Client->send("nav.up", false);
        WAIT_FOR(m_Seen->state() == StrmQtClient::State::Down, 5000);
        m_Server = std::make_unique<FakeStrmQt>(m_Identity, port, tokens);
        QCOMPARE(m_Server->port(), port);
        WAIT_FOR(m_Seen->state() == StrmQtClient::State::Up, 5000);
        m_Client->send("nav.down", false);
        WAIT_FOR(m_Server->actions() == QStringList{"nav.down"}, 3000);
    }

    void pressesMadeWhileDownAreDroppedNotReplayed()
    {
        connectPaired();
        quint16 port = m_Server->port();
        FakeStrmQt::Tokens tokens = m_Server->tokens();
        m_Server.reset();
        for (int i = 0; i < 5; i++) {
            m_Client->send("nav.up", false);
        }
        WAIT_FOR(m_Client->pending() == 0, 10000);
        m_Server = std::make_unique<FakeStrmQt>(m_Identity, port, tokens);
        WAIT_FOR(m_Seen->state() == StrmQtClient::State::Up, 5000);
        QThread::msleep(200);
        QVERIFY(m_Server->actions().isEmpty());
    }

    void repeatsNeverPileUpBehindASlowRequest()
    {
        connectPaired();
        m_Server->actionDelayMs = 300;
        m_Client->send("nav.down", false);
        for (int i = 0; i < 10; i++) {
            m_Client->send("nav.down", true);
        }
        WAIT_FOR(m_Client->pending() == 0, 5000);
        QCOMPARE(m_Server->actions().size(), 1);
    }

    void aStalePressIsDropped()
    {
        connectPaired();
        m_Server->actionDelayMs = 900;
        m_Client->send("nav.up", false);
        m_Client->send("nav.down", false);
        WAIT_FOR(m_Client->pending() == 0, 5000);
        QCOMPARE(m_Server->actions(), QStringList{"nav.up"});
    }

    void anUnknownActionDoesNotBreakTheChannel()
    {
        connectPaired();
        m_Client->send("no.such.action", false);
        m_Client->send("nav.select", false);
        WAIT_FOR(m_Server->actions() == QStringList{"nav.select"}, 3000);
        QCOMPARE(m_Seen->state(), StrmQtClient::State::Up);
    }

    void aDifferentCertificateIsRefusedBeforeAnythingIsSent()
    {
        QString token = m_Server->pairDevice();
        connect(token, CertPin::fingerprint(m_Other.cert)).start();
        WAIT_FOR(m_Seen->state() == StrmQtClient::State::CertChanged, 3000);
        m_Client->send("nav.up", false);
        QThread::msleep(200);
        QCOMPARE(m_Server->requests.load(), 0);

        // Pairing over the wrong pin stops too.
        startPairing(kCode);
        WAIT_FOR(m_Seen->lastPairing() == StrmQtClient::Pairing::CertChanged, 3000);
        QCOMPARE(m_Server->requests.load(), 0);
    }

    void theAnswerToTheCodeNamesStrmQtsSunshine()
    {
        m_Server->setSunshineFingerprint(kSunshine);
        connect(QString());
        startPairing(kCode);
        m_Server->typeCode(kCode);
        WAIT_FOR(m_Seen->paired, 3000);
        QCOMPARE(m_Seen->sunshine, kSunshine);
    }

    void anAnswerWithoutTheSunshineSaysNothing()
    {
        connect(QString());
        startPairing(kCode);
        m_Server->typeCode(kCode);
        WAIT_FOR(m_Seen->paired, 3000);
        QVERIFY(m_Seen->sunshine.isEmpty());
    }

    void askingNamesTheSunshineAndCarriesTheStream()
    {
        m_Server->setSunshineFingerprint(kSunshine);
        QString token = m_Server->pairDevice();
        Vouch v = StrmQtClient::askSunshine("127.0.0.1", m_Server->port(), fingerprint(), token);
        QCOMPARE(v.kind, Vouch::Vouched);
        QCOMPARE(v.fingerprint, kSunshine);
        QVERIFY(v.stream);
        QCOMPARE(*v.stream->width, 3840);
        QCOMPARE(v.stream->codec, QString("auto"));
        QCOMPARE(v.timePort, 8339);
    }

    void askingWithAnUnknownTokenIsUnpaired()
    {
        m_Server->setSunshineFingerprint(kSunshine);
        Vouch v = StrmQtClient::askSunshine("127.0.0.1", m_Server->port(), fingerprint(), "nope");
        QCOMPARE(v.kind, Vouch::Unpaired);
    }

    void askingAStrmQtThatDoesNotSayIsNone()
    {
        QString token = m_Server->pairDevice();
        Vouch v = StrmQtClient::askSunshine("127.0.0.1", m_Server->port(), fingerprint(), token);
        QCOMPARE(v.kind, Vouch::None);
        QVERIFY2(v.stream, "a stream without a fingerprint still carries the stream");
        m_Server->noVouching = true;
        v = StrmQtClient::askSunshine("127.0.0.1", m_Server->port(), fingerprint(), token);
        QCOMPARE(v.kind, Vouch::None);
        QVERIFY(!v.stream);
    }

    void askingAStrmQtThatDoesNotSetTheStreamCarriesNone()
    {
        m_Server->setSunshineFingerprint(kSunshine);
        m_Server->setStream(QByteArray());
        Vouch v = StrmQtClient::askSunshine("127.0.0.1", m_Server->port(), fingerprint(), m_Server->pairDevice());
        QCOMPARE(v.kind, Vouch::Vouched);
        QVERIFY(!v.stream);
    }

    void askingAStrmQtThatIsNotThereIsUnreachable()
    {
        QTcpServer closed;
        closed.listen(QHostAddress::LocalHost, 0);
        quint16 port = closed.serverPort();
        closed.close();
        Vouch v = StrmQtClient::askSunshine("127.0.0.1", port, CertPin::fingerprint(m_Identity.cert), "t");
        QCOMPARE(v.kind, Vouch::Unreachable);
        QVERIFY(!v.stream);
    }

    void askingAnotherCertificateSendsNothing()
    {
        Vouch v = StrmQtClient::askSunshine("127.0.0.1", m_Server->port(), CertPin::fingerprint(m_Other.cert),
                                            m_Server->pairDevice());
        QCOMPARE(v.kind, Vouch::CertChanged);
        QCOMPARE(m_Server->requests.load(), 0);
    }

    void syncPostsTheReportAsIsAndReadsTheDelay()
    {
        QString token = m_Server->pairDevice();
        PinnedHttp http("127.0.0.1", m_Server->port(), fingerprint());
        StrmQtClient::SyncAnswer answer = StrmQtClient::reportSync(http, token, "{\"v\":2,\"picture\":false}");
        QVERIFY(answer.ok);
        QVERIFY(answer.body.contains("\"delayMs\":120"));
        QCOMPARE(m_Server->syncBodies(), QStringList{"{\"v\":2,\"picture\":false}"});
        // No token, or one StrmQt does not know: 401, and no body.
        answer = StrmQtClient::reportSync(http, QString(), "{\"v\":2}");
        QVERIFY(!answer.ok);
        QVERIFY(!answer.unknown);
        QVERIFY(answer.body.isEmpty());
        QCOMPARE(answer.status, 401);
        m_Server->noSync = true;
        answer = StrmQtClient::reportSync(http, token, "{\"v\":2}");
        QVERIFY(answer.unknown);
    }

    void settingsAreReadAndChangedOnTheHost()
    {
        QString token = m_Server->pairDevice();
        PinnedHttp http("127.0.0.1", m_Server->port(), fingerprint());
        StrmQtClient::SyncAnswer answer = StrmQtClient::getSettings(http, token);
        QVERIFY(answer.ok);
        QVERIFY2(answer.body.contains("\"synced\":true"), answer.body.constData());
        answer = StrmQtClient::postSettings(http, token, "{\"route\":\"hdmi\",\"offsetMs\":-20}");
        QVERIFY(answer.ok);
        QVERIFY2(answer.body.contains("\"hdmi\":-20"), answer.body.constData());
        QCOMPARE(m_Server->settingsPosts(), QStringList{"{\"route\":\"hdmi\",\"offsetMs\":-20}"});
        QCOMPARE(StrmQtClient::getSettings(http, QString()).status, 401);
        m_Server->noSettings = true;
        QVERIFY(StrmQtClient::getSettings(http, token).unknown);
    }

    void theHostsSoundIsSubscribedTo()
    {
        QString token = m_Server->pairDevice();
        PinnedHttp http("127.0.0.1", m_Server->port(), fingerprint());
        // The host's sound off (or an older StrmQt): 404, "unknown".
        QVERIFY(StrmQtClient::subscribeAudio(http, token, "{}").unknown);
        const QByteArray answer = "{\"format\":\"none\",\"why\":\"the host's sound is not running\"}";
        m_Server->setAudioAnswer(answer);
        const QByteArray body = "{\"can\":{\"formats\":[\"pcm16\"],\"rates\":[48000],\"channels\":2,\"chirp\":1},\"format\":\"auto\"}";
        StrmQtClient::SyncAnswer reply = StrmQtClient::subscribeAudio(http, token, body);
        QVERIFY(reply.ok);
        QCOMPARE(reply.body, answer);
        const QStringList both{"{}", QString::fromUtf8(body)};
        QCOMPARE(m_Server->audioBodies(), both);
        QCOMPARE(StrmQtClient::subscribeAudio(http, QString(), body).status, 401);
    }
};

int runClientTests(int argc, char** argv)
{
    ClientTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_client.moc"
