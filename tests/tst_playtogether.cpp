#include "certpin.h"
#include "fakestrmqt.h"
#include "json.h"
#include "playtogether.h"
#include "routeoffset.h"
#include "testutil.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTest>

#include <atomic>
#include <memory>

using namespace StrmQt;

namespace {

const QByteArray kMove = "{\"fromMs\":0,\"toMs\":300,\"atHostNs\":5000000000,\"ratePct\":2.0}";

PlayTogether::Report report()
{
    return PlayTogether::Report{120.5, 180.2, 4.0, "bt", 1.5, 3, 1, 90.0, false};
}

QByteArray answerWith(const QByteArray& extra)
{
    return "{\"delayMs\":300,\"tvs\":2,\"synced\":true,\"playing\":true,\"move\":" + kMove + extra + "}";
}

QJsonObject object(const QByteArray& json)
{
    QJsonObject o;
    Json::parseObject(json, &o);
    return o;
}

double num(const QJsonValue& v)
{
    return v.isDouble() ? v.toDouble() : qQNaN();
}

QJsonObject avVectors()
{
    QFile f(":/vectors/sync/av-sync.json");
    if (!f.open(QIODevice::ReadOnly)) {
        return {};
    }
    return QJsonDocument::fromJson(f.readAll()).object();
}

}

// Play together's reports and answers (POST /api/strmlight/sync, v2) and this
// player's settings on the host, against the stand-in StrmQt. Ported from
// PlayTogetherTest.java under the same names.

class PlayTogetherTest : public QObject
{
    Q_OBJECT

    TestIdentity m_Identity;
    std::unique_ptr<FakeStrmQt> m_Server;
    QString m_Token;
    QString m_Fingerprint;
    std::shared_ptr<std::atomic<qint64>> m_Clock;
    std::shared_ptr<std::atomic<int>> m_Local;
    std::unique_ptr<PlayTogether> m_Together;

    std::unique_ptr<PlayTogether> make()
    {
        auto clock = m_Clock;
        auto local = m_Local;
        return std::make_unique<PlayTogether>(
                "127.0.0.1", m_Server->port(), m_Fingerprint, m_Token, [local]() { return local->load(); },
                [clock]() { return clock->load(); });
    }

    void advanceMs(qint64 ms) { *m_Clock += ms * 1'000'000LL; }

private slots:
    void initTestCase() { m_Identity = TestIdentity::make("StrmQt"); }

    void init()
    {
        m_Server = std::make_unique<FakeStrmQt>(m_Identity);
        m_Token = m_Server->pairDevice();
        m_Fingerprint = CertPin::fetch("127.0.0.1", m_Server->port(), 2000);
        m_Clock = std::make_shared<std::atomic<qint64>>(1'000'000'000LL);
        m_Local = std::make_shared<std::atomic<int>>(0);
        m_Together = make();
    }

    void cleanup()
    {
        m_Together.reset();
        m_Server.reset();
    }

    void settingsReadCalibratedAt()
    {
        auto s = PlayTogether::Settings::fromJson(object(
                "{\"synced\":true,\"offsets\":{},\"calibrated\":{"
                "\"hdmi\":{\"ms\":12,\"at\":\"2026-11-19T14:03:22Z\",\"spreadMs\":0.4,\"mode\":\"near\",\"reference\":false},"
                "\"bt\":{\"at\":7},\"speaker\":\"junk\",\"other\":{},\"x\":null,\"flac\":{\"at\":\"\"}}}"));
        QCOMPARE(s.calibratedAt.size(), 1);
        QCOMPARE(s.calibratedAt.value("hdmi"), QString("2026-11-19T14:03:22Z"));
        // Missing, empty, or not an object: nothing, and no crash.
        QVERIFY(PlayTogether::Settings::fromJson(object("{}")).calibratedAt.isEmpty());
        QVERIFY(PlayTogether::Settings::fromJson(object("{\"calibrated\":{}}")).calibratedAt.isEmpty());
        QVERIFY(PlayTogether::Settings::fromJson(object("{\"calibrated\":[1,2]}")).calibratedAt.isEmpty());
        QVERIFY(PlayTogether::Settings::fromJson(object("{\"calibrated\":null}")).calibratedAt.isEmpty());
    }

    void reportCarriesVersion4Fields()
    {
        m_Server->setSyncAnswer("{\"delayMs\":0}");
        m_Together->setReport(report());
        QVERIFY(m_Together->tick());
        QString body = m_Server->syncBodies().value(0);
        QVERIFY2(body.contains("\"v\":4"), qPrintable(body));
        QVERIFY2(body.contains("\"p95Ms\":180.2"), qPrintable(body));
        QVERIFY2(body.contains("\"p50Ms\":120.5"), qPrintable(body));
        QVERIFY2(body.contains("\"route\":\"bt\""), qPrintable(body));
        QVERIFY2(body.contains("\"late\":3"), qPrintable(body));
        // A StrmQt from before v2 (0.9.x) reads only latencyMs: the p95, so it still counts this player.
        QVERIFY2(body.contains("\"latencyMs\":180.2"), qPrintable(body));
        QVERIFY(QJsonDocument::fromJson(body.toUtf8()).isObject());
    }

    void aSignedFigureUnderAHundredthOfAMsIsNeverMinusZero()
    {
        PlayTogether::Report r = report();
        r.errorMs = -0.01;
        m_Together->setReport(r);
        const QByteArray json = m_Together->reportJson();
        QVERIFY2(json.contains("\"errorMs\":0.0") && !json.contains("-0.0"), json.constData());
    }

    void latencyMsIsLeftOutUntilMeasured()
    {
        m_Server->setSyncAnswer("{\"delayMs\":0}");
        m_Together->tick();
        QVERIFY2(!m_Server->syncBodies().value(0).contains("latencyMs"), qPrintable(m_Server->syncBodies().value(0)));
    }

    void routeIsOtherUntilThereIsAReport()
    {
        m_Server->setSyncAnswer("{\"delayMs\":0}");
        m_Together->tick();
        QVERIFY2(m_Server->syncBodies().value(0).contains("\"route\":\"other\""),
                 qPrintable(m_Server->syncBodies().value(0)));
    }

    void answerParsesTheMove()
    {
        auto a = PlayTogether::answer(answerWith(",\"tunables\":{\"jumpMs\":40},"
                                                 "\"settings\":{\"synced\":false,\"offsets\":{\"hdmi\":-20,\"bt\":150},"
                                                 "\"migrated\":true}"));
        QVERIFY(a);
        QCOMPARE(a->move.fromMs(), 0);
        QCOMPARE(a->move.toMs(), 300);
        QCOMPARE(a->move.atHostNs(), 5'000'000'000LL);
        QCOMPARE(a->tvs, 2);
        QVERIFY(a->playing);
        QCOMPARE(a->tunables.jumpMs, 40);
        QVERIFY(a->settings);
        QVERIFY(!a->settings->synced);
        QVERIFY(a->settings->migrated);
        QCOMPARE(a->settings->offsets.value("bt"), 150);
        QCOMPARE(a->settings->offsets.value("hdmi"), -20);
    }

    void answerParsesThePreviousMove()
    {
        auto a = PlayTogether::answer("{\"delayMs\":400,\"tvs\":2,"
                                      "\"prev\":{\"fromMs\":0,\"toMs\":320,\"atHostNs\":\"5000000000\",\"ratePct\":3.0},"
                                      "\"move\":{\"fromMs\":320,\"toMs\":400,\"atHostNs\":\"17000000000\",\"ratePct\":2.0}}");
        QVERIFY(a);
        QVERIFY(a->prev);
        QCOMPARE(a->prev->fromMs(), 0);
        QCOMPARE(a->prev->toMs(), 320);
        QCOMPARE(a->prev->atHostNs(), 5'000'000'000LL);
        QCOMPARE(a->move.toMs(), 400);
        // Absent, or not a move: none, and the answer still stands.
        QVERIFY(!PlayTogether::answer(answerWith(""))->prev);
        auto garbage = PlayTogether::answer(answerWith(",\"prev\":{\"fromMs\":\"x\"}"));
        QVERIFY(garbage);
        QVERIFY(!garbage->prev);
        QVERIFY(!PlayTogether::answer("{\"delayMs\":72,\"prev\":7}")->prev);

        m_Server->setSyncAnswer(answerWith(",\"prev\":{\"fromMs\":100,\"toMs\":0,\"atHostNs\":1}"));
        m_Together->tick();
        QVERIFY(m_Together->prevMove());
        QCOMPARE(m_Together->prevMove()->fromMs(), 100);
        m_Server->setSyncAnswer(answerWith(""));
        m_Together->tick();
        QVERIFY(!m_Together->prevMove());
    }

    void aNegativeErrorIsReported()
    {
        m_Server->setSyncAnswer("{\"delayMs\":0}");
        m_Together->setReport(PlayTogether::Report{120.5, 180.2, 4.0, "bt", -2.5, 3, 1, 90.0, false});
        m_Together->tick();
        QVERIFY2(m_Server->syncBodies().value(0).contains("\"errorMs\":-2.5"), qPrintable(m_Server->syncBodies().value(0)));
        // Not measured: left out.
        m_Together->setReport(PlayTogether::Report{-1, -1, -1, "bt", qQNaN(), 0, 0, -1, false});
        m_Together->tick();
        QVERIFY2(!m_Server->syncBodies().value(1).contains("errorMs"), qPrintable(m_Server->syncBodies().value(1)));
        QVERIFY2(!m_Server->syncBodies().value(1).contains("p50Ms"), qPrintable(m_Server->syncBodies().value(1)));
    }

    void anAnswerWithoutAMoveHoldsItsDelay()
    {
        auto a = PlayTogether::answer("{\"delayMs\":72,\"tvs\":2}");
        QVERIFY(a);
        QCOMPARE(a->move.toMs(), 72);
        QCOMPARE(a->move.fromMs(), 72);
        QVERIFY(a->synced);
        QVERIFY(!a->settings);
        QVERIFY(!PlayTogether::answer("{\"delayMs\":-5}"));
        QVERIFY(!PlayTogether::answer("{\"delayMs\":\"72\"}"));
        QVERIFY(!PlayTogether::answer("{}"));
        QVERIFY(!PlayTogether::answer("nope"));
        QVERIFY(!PlayTogether::answer(QByteArray()));
    }

    void answerOver1500IsRejected()
    {
        QVERIFY(!PlayTogether::answer("{\"delayMs\":1501,\"tvs\":2}"));
        QVERIFY(PlayTogether::answer("{\"delayMs\":1500,\"tvs\":2}"));
        m_Server->setSyncAnswer(answerWith(""));
        m_Together->tick();
        QCOMPARE(m_Together->move().toMs(), 300);
        m_Server->setSyncAnswer("{\"delayMs\":2000,\"tvs\":2,\"move\":{\"fromMs\":300,\"toMs\":2000,\"atHostNs\":1}}");
        m_Together->tick();
        QCOMPARE(m_Together->move().toMs(), 300);
    }

    // Beyond the Android tests: a hostile or broken host's move whose
    // atHostNs is not a number is not taken, and the move held stays.
    void anUnparsableMoveKeepsTheOldOne()
    {
        m_Server->setSyncAnswer(answerWith(""));
        m_Together->tick();
        DelayMove before = m_Together->move();
        QCOMPARE(before.toMs(), 300);
        m_Server->setSyncAnswer("{\"delayMs\":100,\"move\":{\"fromMs\":0,\"toMs\":100,\"atHostNs\":\"x\",\"ratePct\":3}}");
        QVERIFY(m_Together->tick());
        QVERIFY(m_Together->move() == before);
        // Nor is a move over the cap, or a NaN or negative rate taken as anything but the cap.
        QVERIFY(!PlayTogether::answer("{\"delayMs\":100,\"move\":{\"fromMs\":0,\"toMs\":1600,\"atHostNs\":\"1\"}}"));
        auto negative = PlayTogether::answer("{\"delayMs\":100,\"move\":{\"fromMs\":0,\"toMs\":100,\"atHostNs\":\"1\",\"ratePct\":-4}}");
        QVERIFY(negative);
        QCOMPARE(negative->move.ratePct(), 3.0);
    }

    // The host's CLOCK_MONOTONIC is never negative: a move before 0 is
    // garbage, and the answer is not taken.
    void aMoveBeforeTheHostsClockBeganIsRejected()
    {
        QVERIFY(!PlayTogether::answer(
                "{\"delayMs\":100,\"move\":{\"fromMs\":0,\"toMs\":100,\"atHostNs\":\"-9223372036854775000\"}}"));
        auto prev = PlayTogether::answer(
                "{\"delayMs\":100,\"prev\":{\"fromMs\":0,\"toMs\":100,\"atHostNs\":\"-5\"}}");
        QVERIFY(prev);
        QVERIFY(!prev->prev);
    }

    void keepsTheLastMoveFor30sOfSilenceThenHoldsZero()
    {
        m_Server->setSyncAnswer(answerWith(""));
        m_Together->tick();
        QCOMPARE(m_Together->move().toMs(), 300);
        m_Server->syncFails = true;
        // D(t) is one function of host time: a few seconds without answers keep it.
        advanceMs(6000);
        QVERIFY(m_Together->tick());
        QCOMPARE(m_Together->move().toMs(), 300);
        advanceMs(23'000);
        QVERIFY(m_Together->tick());
        QCOMPARE(m_Together->move().toMs(), 300);
        advanceMs(2000);
        QVERIFY(m_Together->tick());
        QCOMPARE(m_Together->move().toMs(), 0);
        QCOMPARE(m_Together->move().fromMs(), 0);
    }

    void oldHost404StopsReporting()
    {
        m_Server->noSync = true;
        QVERIFY(!m_Together->tick());
        QCOMPARE(m_Together->move().toMs(), 0);
        QVERIFY(m_Together->synced());
    }

    void aTargetGoesWithAnUnknownHostOrAfterThirtySecondsWithoutAnswer()
    {
        const QByteArray withTarget = "{\"delayMs\":0,\"target\":{\"pictureMs\":120,\"lipSync\":true}}";
        m_Server->setSyncAnswer(withTarget);
        QVERIFY(m_Together->tick());
        QVERIFY(m_Together->target());
        // A host that no longer knows the endpoint (404): nothing of it is kept.
        m_Server->noSync = true;
        m_Together->tick();
        QVERIFY(!m_Together->target());
        m_Server->noSync = false;
        m_Server->setSyncAnswer(withTarget);
        QVERIFY(m_Together->tick());
        QVERIFY(m_Together->target());
        // Answers that cannot be read: kept for a while, then let go.
        m_Server->setSyncAnswer("not json");
        advanceMs(29'000);
        m_Together->tick();
        QVERIFY(m_Together->target());
        advanceMs(2'000);
        m_Together->tick();
        QVERIFY(!m_Together->target());
    }

    void anOlderModeSwitchIsIgnored()
    {
        ModeSwitch synced{true, 100, false};
        ModeSwitch instant{false, 5'000, false};
        QVERIFY(!m_Together->modes());
        QVERIFY(m_Together->setModeFromStream(instant, synced));
        QCOMPARE(m_Together->modes()->prev, std::optional<ModeSwitch>(synced));
        QVERIFY(!m_Together->setModeFromStream(ModeSwitch{false, 5'000, false}, std::nullopt));
        QVERIFY(!m_Together->setModeFromStream(ModeSwitch{true, 4'000, true}, std::nullopt));
        QVERIFY(!m_Together->setModeFromStream(std::nullopt, std::nullopt));
        QCOMPARE(m_Together->modes()->mode, instant);
        QCOMPARE(m_Together->modes()->prev, std::optional<ModeSwitch>(synced));
        ModeSwitch back{true, 9'000, true};
        QVERIFY(m_Together->setModeFromStream(back, instant));
        QCOMPARE(m_Together->modes()->mode, back);
        // An answer that carries a mode feeds it; one without has none.
        auto a = PlayTogether::answer("{\"delayMs\":0,\"mode\":{\"synced\":false,\"atHostNs\":\"12000\"},"
                                      "\"prevMode\":{\"synced\":true,\"atHostNs\":9000}}");
        QVERIFY(a && a->mode && a->prevMode);
        QVERIFY(!a->mode->synced);
        QCOMPARE(a->mode->atHostNs, qint64(12'000));
        QCOMPARE(a->prevMode->atHostNs, qint64(9'000));
        QVERIFY(!PlayTogether::answer("{\"delayMs\":0}")->mode);
    }

    void clearingModesDropsTheWholePair()
    {
        m_Together->setModeFromStream(ModeSwitch{false, 5, false}, ModeSwitch{true, 0, false});
        m_Together->clearModes();
        QVERIFY(!m_Together->modes());
        // Anything is newer than nothing.
        QVERIFY(m_Together->setModeFromStream(ModeSwitch{true, 1, false}, std::nullopt));
    }

    void theReportSaysItPlaysModes()
    {
        m_Server->setSyncAnswer("{\"delayMs\":0}");
        QVERIFY(m_Together->tick());
        QVERIFY2(m_Server->syncBodies().value(0).contains("\"modes\":1"), qPrintable(m_Server->syncBodies().value(0)));
    }

    void theHostsModesLastOnlyWhileItSendsThem()
    {
        const QByteArray withMode = "{\"delayMs\":0,\"mode\":{\"synced\":false,\"atHostNs\":7000,\"jump\":false},"
                                    "\"prevMode\":{\"synced\":true,\"atHostNs\":0}}";
        m_Server->setSyncAnswer(withMode);
        QVERIFY(m_Together->tick());
        QVERIFY(m_Together->modes());
        QCOMPARE(m_Together->modes()->mode.atHostNs, qint64(7000));
        // The host puts the mode in every answer while it runs modes: none means it does not.
        m_Server->setSyncAnswer("{\"delayMs\":0}");
        QVERIFY(m_Together->tick());
        QVERIFY(!m_Together->modes());
        // A host that no longer knows the endpoint (404).
        m_Server->setSyncAnswer(withMode);
        m_Together->tick();
        QVERIFY(m_Together->modes());
        m_Server->noSync = true;
        m_Together->tick();
        QVERIFY(!m_Together->modes());
        m_Server->noSync = false;
        // Answers that cannot be read: kept for a while, then let go.
        m_Server->setSyncAnswer(withMode);
        m_Together->tick();
        m_Server->setSyncAnswer("not json");
        advanceMs(29'000);
        m_Together->tick();
        QVERIFY(m_Together->modes());
        advanceMs(2'000);
        m_Together->tick();
        QVERIFY(!m_Together->modes());
    }

    void soundPassingIsTheWritersSay()
    {
        QVERIFY(!m_Together->soundPassing());
        m_Together->setSoundPassing(true);
        QVERIFY(m_Together->soundPassing());
        m_Together->setSoundPassing(false);
        QVERIFY(!m_Together->soundPassing());
    }

    void aTvSwitchedOffHoldsZero()
    {
        m_Server->setSyncAnswer(answerWith(""));
        m_Together->tick();
        m_Server->setSyncAnswer("{\"delayMs\":0,\"tvs\":2,\"synced\":false}");
        m_Together->tick();
        QVERIFY(!m_Together->synced());
        QCOMPARE(m_Together->move().toMs(), 0);
    }

    void localOffsetIsMigratedOnce()
    {
        *m_Local = 35;
        m_Server->setSyncAnswer(answerWith(",\"settings\":{\"synced\":true,\"offsets\":{},\"migrated\":false}"));
        m_Together->setReport(report());
        m_Together->tick();
        QCOMPARE(m_Server->settingsPosts().size(), 1);
        QCOMPARE(m_Server->settingsPosts().value(0), QString("{\"route\":\"bt\",\"migrateOffsetMs\":35}"));
        QCOMPARE(m_Together->offsetMsFor("bt"), 35); // the host's reply to the POST
        // Even if a later answer still said not migrated, it is not sent twice.
        m_Server->setSyncAnswer(answerWith(",\"settings\":{\"synced\":true,\"offsets\":{\"bt\":35},\"migrated\":false}"));
        m_Together->tick();
        QCOMPARE(m_Server->settingsPosts().size(), 1);
        QCOMPARE(m_Together->offsetMsFor("bt"), 35);
    }

    // RouteOffsetTest, the part that needs a host.
    void switchesOffsetWhenTheRouteChanges()
    {
        const qint64 MS = 1'000'000LL;
        auto hostOffsets = [this](const QByteArray& offsets) {
            m_Server->setSyncAnswer(answerWith(",\"settings\":{\"synced\":true,\"offsets\":" + offsets + ",\"migrated\":true}"));
            m_Together->tick();
        };
        hostOffsets("{\"hdmi\":-20,\"bt\":150}");
        PlayTogether* together = m_Together.get();
        RouteOffset offsets([together](const QString& route) { return together->offsetMsFor(route); });
        QString routed = "hdmi";
        auto ask = [&routed]() { return routed; };
        qint64 now = 5'000'000'000LL;
        QCOMPARE(offsets.routeAt(now, ask), QString("hdmi"));
        QCOMPARE(offsets.offsetNs("hdmi"), -20 * MS);

        // Headphones paired: not seen until the route is next asked, a second on.
        routed = "bt";
        QCOMPARE(offsets.routeAt(now + 500 * MS, ask), QString("hdmi"));
        QCOMPARE(offsets.routeAt(now + 1000 * MS, ask), QString("bt"));
        QCOMPARE(offsets.offsetNs("bt"), 150 * MS);

        // Live: the host's new offset for the route is the next one used.
        hostOffsets("{\"hdmi\":-20,\"bt\":200}");
        QCOMPARE(offsets.offsetNs("bt"), 200 * MS);
        QCOMPARE(offsets.offsetNs("speaker"), 0LL);

        // Without a host to ask there is no offset.
        QCOMPARE(RouteOffset(nullptr).offsetNs("bt"), 0LL);
    }

    void migrationWaitsForTheRealRoute()
    {
        *m_Local = 35;
        m_Server->setSyncAnswer(answerWith(",\"settings\":{\"synced\":true,\"offsets\":{},\"migrated\":false}"));
        m_Together->tick(); // no report yet: the route would be a guess
        QCOMPARE(m_Server->settingsPosts().size(), 0);
        m_Together->setReport(report());
        m_Together->tick();
        QCOMPARE(m_Server->settingsPosts().size(), 1);
        QCOMPARE(m_Server->settingsPosts().value(0), QString("{\"route\":\"bt\",\"migrateOffsetMs\":35}"));
    }

    void aFailedMigrationIsTriedAgain()
    {
        *m_Local = 35;
        m_Server->setSyncAnswer(answerWith(",\"settings\":{\"synced\":true,\"offsets\":{},\"migrated\":false}"));
        m_Together->setReport(report());
        m_Server->settingsFails = true;
        m_Together->tick();
        QCOMPARE(m_Server->settingsPosts().size(), 1);
        QVERIFY(!m_Server->settingsMigrated);
        m_Server->settingsFails = false;
        m_Together->tick();
        QCOMPARE(m_Server->settingsPosts().size(), 2);
        QVERIFY(m_Server->settingsMigrated);
        m_Together->tick();
        QCOMPARE(m_Server->settingsPosts().size(), 2);
    }

    void nothingIsMigratedWhenThereIsNoLocalOffsetOrTheHostHasIt()
    {
        m_Server->setSyncAnswer(answerWith(",\"settings\":{\"synced\":true,\"offsets\":{},\"migrated\":false}"));
        m_Together->tick();
        *m_Local = 35;
        m_Server->setSyncAnswer(answerWith(",\"settings\":{\"synced\":true,\"offsets\":{},\"migrated\":true}"));
        std::unique_ptr<PlayTogether> other = make();
        other->tick();
        QCOMPARE(m_Server->settingsPosts().size(), 0);
    }

    void offsetPerRouteComesFromTheHost()
    {
        *m_Local = 35;
        QCOMPARE(m_Together->offsetMsFor("hdmi"), 35); // the host has not answered yet
        m_Server->setSyncAnswer(
                answerWith(",\"settings\":{\"synced\":true,\"offsets\":{\"hdmi\":-20,\"bt\":150},\"migrated\":true}"));
        m_Together->tick();
        QCOMPARE(m_Together->offsetMsFor("hdmi"), -20);
        QCOMPARE(m_Together->offsetMsFor("bt"), 150);
        QCOMPARE(m_Together->offsetMsFor("speaker"), 0);
    }

    void userChangesGoToTheHost()
    {
        m_Together->postNow("{\"synced\":false}");
        QVERIFY(!m_Together->synced());
        m_Together->postNow("{\"route\":\"bt\",\"offsetMs\":80}");
        QCOMPARE(m_Together->offsetMsFor("bt"), 80);
        QCOMPARE(m_Server->settingsPosts().value(1), QString("{\"route\":\"bt\",\"offsetMs\":80}"));
    }

    void userSwitchPostsSynced()
    {
        m_Together->setSyncedByUser(false);
        WAIT_FOR(m_Server->settingsPosts().size() >= 1, 2000);
        QCOMPARE(m_Server->settingsPosts().value(0), QString("{\"synced\":false}"));
        QVERIFY(!m_Together->synced());
    }

    void userOffsetPostsForTheCurrentRoute()
    {
        QVERIFY(!m_Together->hasSettings());
        m_Together->setReport(report());
        QCOMPARE(m_Together->route(), QString("bt"));
        m_Together->setOffsetByUser(m_Together->route(), -20);
        WAIT_FOR(m_Server->settingsPosts().size() >= 1, 2000);
        QCOMPARE(m_Server->settingsPosts().value(0), QString("{\"route\":\"bt\",\"offsetMs\":-20}"));
        QCOMPARE(m_Together->offsetMsFor("bt"), -20);
        QVERIFY(m_Together->hasSettings());
    }

    void aMoveFromTheStreamIsTakenOnlyWhenNewer()
    {
        DelayMove first(0, 300, 5'000'000'000LL, 2.0);
        DelayMove before = DelayMove::hold(0);
        QVERIFY(m_Together->setMoveFromStream(first, before));
        QCOMPARE(m_Together->move().toMs(), 300);
        QCOMPARE(m_Together->prevMove()->toMs(), 0);
        // The same move again changes nothing; an older one is never gone back to.
        QVERIFY(!m_Together->setMoveFromStream(DelayMove(0, 300, 5'000'000'000LL, 2.0), std::nullopt));
        QCOMPARE(m_Together->prevMove()->toMs(), 0);
        QVERIFY(!m_Together->setMoveFromStream(DelayMove(0, 100, 4'000'000'000LL, 2.0), std::nullopt));
        QCOMPARE(m_Together->move().toMs(), 300);
        QVERIFY(!m_Together->setMoveFromStream(std::nullopt, std::nullopt));
        // A later one, or one at the same time that differs, is taken.
        QVERIFY(m_Together->setMoveFromStream(DelayMove(0, 250, 5'000'000'000LL, 2.0), before));
        QCOMPARE(m_Together->move().toMs(), 250);
        DelayMove next(250, 400, 9'000'000'000LL, 1.0);
        QVERIFY(m_Together->setMoveFromStream(next, m_Together->move()));
        QCOMPARE(m_Together->move().toMs(), 400);
        QCOMPARE(m_Together->prevMove()->toMs(), 250);
    }

    // --- Report v4 (av) and the answer's target (Android 0.9.5-rc2..rc4) ---

    void thePictureWaitsForItsSoundOnlyWhileSomethingPlays()
    {
        m_Together->setLipSyncNs(480'000'000LL);
        QCOMPARE(m_Together->lipSyncNs(), 0LL);
        m_Server->setSyncAnswer("{\"delayMs\":0,\"tvs\":1,\"synced\":true,\"playing\":true}");
        QVERIFY(m_Together->tick());
        QCOMPARE(m_Together->lipSyncNs(), 480'000'000LL);
        m_Server->setSyncAnswer("{\"delayMs\":0,\"tvs\":1,\"synced\":true,\"playing\":false}");
        QVERIFY(m_Together->tick());
        QCOMPARE(m_Together->lipSyncNs(), 0LL);
        m_Server->setSyncAnswer("{\"delayMs\":0,\"tvs\":1,\"synced\":true,\"playing\":true}");
        QVERIFY(m_Together->tick());
        m_Together->setLipSyncNs(-3);
        QCOMPARE(m_Together->lipSyncNs(), 0LL);
    }

    void aTargetDoesNotOutliveItsAnswerOrSession()
    {
        m_Server->setSyncAnswer(answerWith(",\"target\":{\"pictureMs\":483,\"lipSync\":false}"));
        QVERIFY(m_Together->tick());
        QVERIFY(m_Together->target());
        QCOMPARE(m_Together->target()->pictureMs, std::optional<int>(483));
        QCOMPARE(m_Together->target()->lipSync, std::optional<bool>(false));
        m_Server->setSyncAnswer(answerWith(""));
        QVERIFY(m_Together->tick());
        QVERIFY(!m_Together->target());
        m_Server->setSyncAnswer(answerWith(",\"target\":{\"pictureMs\":200,\"lipSync\":true}"));
        QVERIFY(m_Together->tick());
        QCOMPARE(m_Together->target()->lipSync, std::optional<bool>(true));
        m_Server->setSyncAnswer(answerWith(",\"target\":7"));
        QVERIFY(m_Together->tick());
        QVERIFY(!m_Together->target());
        m_Server->setSyncAnswer(answerWith(",\"target\":{\"pictureMs\":200,\"lipSync\":true}"));
        QVERIFY(m_Together->tick());
        QVERIFY(m_Together->target());
        m_Together->stop();
        QVERIFY(!m_Together->target());
    }

    void ownSoundIsTheWritersFigureUngated()
    {
        m_Together->setLipSyncNs(480'000'000LL);
        QCOMPARE(m_Together->lipSyncNs(), 0LL);
        QCOMPARE(m_Together->ownSoundNs(), 480'000'000LL);
        m_Together->setLipSyncNs(-3);
        QCOMPARE(m_Together->ownSoundNs(), 0LL);
    }

    void soundModeSaysDownEasingOrAtD()
    {
        QCOMPARE(PlayTogether::soundMode(true, true, true, QString(), 0), QString("down"));
        QCOMPARE(PlayTogether::soundMode(true, false, true, QString(), 0), QString("easing"));
        QCOMPARE(PlayTogether::soundMode(true, false, false, "down", 0), QString("atD"));
    }

    void aBlipOffDIsNotReportedAsSoonAtOnce()
    {
        const qint64 s = 1'000'000'000LL;
        QCOMPARE(PlayTogether::soundMode(false, false, false, "down", s), QString("down"));
        QCOMPARE(PlayTogether::soundMode(false, false, false, "down", PlayTogether::kAvAsSoonAfterNs), QString("asSoon"));
        QCOMPARE(PlayTogether::soundMode(false, true, true, QString(), 0), QString("asSoon"));
    }

    void avEncodeMatchesTheVectors()
    {
        QJsonArray list = avVectors().value("encode").toArray();
        QCOMPARE(list.size(), 9);
        for (const QJsonValue& v : list) {
            QJsonObject c = v.toObject();
            QJsonObject s = c.value("snapshot").toObject();
            PlayTogether::Av av;
            av.mode = s.value("mode").toString();
            av.soundMs = num(s.value("soundMs"));
            av.pictureMs = num(s.value("pictureMs"));
            av.pictureTargetMs = num(s.value("pictureTargetMs"));
            av.easeMs = num(s.value("easeMs"));
            av.offsetMs = int(num(s.value("offsetMs")));
            QCOMPARE(QString(PlayTogether::avJson(av)), c.value("json").toString());
        }
    }

    void targetMatchesTheVectors()
    {
        QJsonArray list = avVectors().value("target").toArray();
        QCOMPARE(list.size(), 13);
        for (const QJsonValue& v : list) {
            QJsonObject c = v.toObject();
            QString about = c.value("about").toString();
            QByteArray text = c.value("json").toString().toUtf8();
            std::optional<PlayTogether::Answer> a = PlayTogether::answer("{\"delayMs\":0,\"target\":" + text + "}");
            QVERIFY2(a, qPrintable(about));
            QJsonObject kept = c.value("kept").toObject();
            QJsonValue ms = kept.value("pictureMs");
            QJsonValue lip = kept.value("lipSync");
            if (!a->target) {
                QVERIFY2(ms.isNull() && lip.isNull(), qPrintable(about));
                continue;
            }
            if (ms.isNull()) {
                QVERIFY2(!a->target->pictureMs, qPrintable(about));
            } else {
                QCOMPARE(a->target->pictureMs, std::optional<int>(int(ms.toDouble())));
            }
            if (lip.isNull()) {
                QVERIFY2(!a->target->lipSync, qPrintable(about));
            } else {
                QCOMPARE(a->target->lipSync, std::optional<bool>(lip.toBool()));
            }
        }
    }

    void anAnswerWithoutATargetHasNone()
    {
        std::optional<PlayTogether::Answer> a = PlayTogether::answer("{\"delayMs\":120}");
        QVERIFY(a);
        QVERIFY(!a->target);
    }

    void theReportIsV4AndCarriesAvOnceThereIsAMode()
    {
        QVERIFY(m_Together->reportJson().startsWith("{\"v\":4,"));
        QVERIFY(!m_Together->reportJson().contains("\"av\""));
        m_Together->setAudioAv("atD", 482.0, -12.0, 150);
        m_Together->setPictureAv(480.5, 483.0);
        QVERIFY2(m_Together->reportJson().contains(
                         ",\"av\":{\"mode\":\"atD\",\"soundMs\":482.0,\"pictureMs\":480.5,\"pictureTargetMs\":483.0,"
                         "\"easeMs\":-12.0,\"offsetMs\":150}"),
                 m_Together->reportJson().constData());
        m_Together->setAudioAv(QString(), qQNaN(), qQNaN(), 0);
        QVERIFY(!m_Together->reportJson().contains("\"av\""));
    }

    void aStoppedWriterClearsOnlyItsOwnPlan()
    {
        auto old = std::make_shared<GlidePlan>(std::nullopt, DelayMove::hold(0), -1, true);
        auto next = std::make_shared<GlidePlan>(std::nullopt, DelayMove::hold(0), -1, false);
        m_Together->setPlan(old);
        m_Together->clearPlan(old);
        QVERIFY(!m_Together->plan());
        // A writer that stops after the next one (or the Scheduler) published its plan leaves it.
        m_Together->setPlan(next);
        m_Together->clearPlan(old);
        QCOMPARE(m_Together->plan(), next);
        m_Together->clearPlan(nullptr);
        QCOMPARE(m_Together->plan(), next);
    }

    // Beyond the Android tests: until the first picture the host is told four
    // times a second, so it draws its screen again soon; then once a second.
    void pictureFalseIsSentFourTimesASecondUntilThePicture()
    {
        m_Server->setSyncAnswer("{\"delayMs\":0}");
        m_Together->start();
        QThread::msleep(1100);
        QStringList before = m_Server->syncBodies();
        QVERIFY2(before.size() >= 3, qPrintable(QString::number(before.size())));
        for (const QString& body : before) {
            QVERIFY2(body.contains("\"picture\":false"), qPrintable(body));
        }
        m_Together->setPicture();
        QThread::msleep(300); // the report already scheduled
        int from = m_Server->syncBodies().size();
        QThread::msleep(2100);
        QStringList after = m_Server->syncBodies().mid(from);
        QVERIFY2(after.size() >= 1 && after.size() <= 3, qPrintable(QString::number(after.size())));
        for (const QString& body : after) {
            QVERIFY2(body.contains("\"picture\":true"), qPrintable(body));
        }
        m_Together->stop();
        int stopped = m_Server->syncBodies().size();
        QThread::msleep(1200);
        QCOMPARE(m_Server->syncBodies().size(), stopped);
    }

    // Without the token the host answers 401: nothing is taken from it, and
    // the reporter goes on (the token may come back after pairing again).
    void aRefusedTokenChangesNothing()
    {
        m_Server->removeAllTokens();
        m_Server->setSyncAnswer(answerWith(""));
        QVERIFY(m_Together->tick());
        QCOMPARE(m_Together->move().toMs(), 0);
        QVERIFY(!m_Together->answered());
        QVERIFY(!m_Together->postNow("{\"synced\":false}"));
        QVERIFY(m_Together->synced());
    }
};

int runPlayTogetherTests(int argc, char** argv)
{
    PlayTogetherTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_playtogether.moc"
