#include "certpin.h"
#include "fakestrmqt.h"
#include "hostsettings.h"
#include "json.h"
#include "playtogether.h"
#include "testutil.h"

#include <QJsonObject>
#include <QTest>

#include <atomic>
#include <memory>

using namespace StrmQt;

// This player's settings on the host, from Settings, against the stand-in
// StrmQt. Ported from Android's HostSettingsTest (58811a9d) under the same
// names; Dolby, passthrough and the Preference plumbing are not the PC's.
class HostSettingsTest : public QObject
{
    Q_OBJECT

    TestIdentity m_Identity;
    std::unique_ptr<FakeStrmQt> m_Server;
    QString m_Token;
    QString m_Fingerprint;
    std::shared_ptr<PlayTogether> m_Together;

    std::unique_ptr<HostSettings> make(bool paired = true)
    {
        auto together = [this]() { return m_Together; };
        if (!paired) {
            return std::make_unique<HostSettings>(QString(), 0, QString(), QString(), [] { return QString("other"); },
                                                  together);
        }
        return std::make_unique<HostSettings>("127.0.0.1", m_Server->port(), m_Fingerprint, m_Token,
                                              [] { return QString("hdmi"); }, together);
    }

    static QString text(const QString& iso, const char* locale, const QTimeZone& zone)
    {
        return HostSettings::calibratedText(iso, QLocale(QString::fromLatin1(locale)), zone);
    }

private slots:
    void initTestCase() { m_Identity = TestIdentity::make("StrmQt"); }

    void init()
    {
        m_Server = std::make_unique<FakeStrmQt>(m_Identity);
        m_Token = m_Server->pairDevice();
        m_Fingerprint = CertPin::fetch("127.0.0.1", m_Server->port(), 2000);
    }

    void cleanup()
    {
        m_Together.reset();
        m_Server.reset();
    }

    void loadsFromTheHostWithNoStreamAndAChangePosts()
    {
        m_Server->settingsSynced = false;
        m_Server->setSettingsOffset("hdmi", -20);
        auto host = make();
        QVERIFY(host->load());
        QVERIFY(host->online());
        QVERIFY(!host->synced());
        QCOMPARE(host->offsetMs("hdmi"), -20);
        QCOMPARE(host->route(), QString("hdmi"));

        QVERIFY(host->setSynced(true));
        QCOMPARE(m_Server->settingsPosts().value(0), QString("{\"synced\":true}"));
        QVERIFY(host->synced());
        QVERIFY(host->setOffset("hdmi", 15));
        QCOMPARE(m_Server->settingsPosts().value(1), QString("{\"route\":\"hdmi\",\"offsetMs\":15}"));
        QCOMPARE(host->offsetMs("hdmi"), 15);
    }

    void formatPostsToTheHost()
    {
        m_Server->setSettingsFormat("flac");
        auto host = make();
        QVERIFY(host->load());
        QCOMPARE(host->format(), QString("flac"));
        QVERIFY(host->setFormat("opus"));
        QCOMPARE(m_Server->settingsPosts().value(0), QString("{\"format\":\"opus\"}"));
        QCOMPARE(m_Server->settingsFormat(), QString("opus"));
        QCOMPARE(host->format(), QString("opus"));
        // Nonsense is not sent.
        QVERIFY(!host->setFormat("mp3"));
        QCOMPARE(m_Server->settingsPosts().size(), 1);
        // A host that says nothing of it means auto.
        QJsonObject o;
        Json::parseObject("{\"synced\":true}", &o);
        QCOMPARE(PlayTogether::Settings::fromJson(o).format, QString("auto"));
    }

    void anOldHostDisablesFormat()
    {
        m_Server->noSettings = true;
        auto host = make();
        QVERIFY(!host->load());
        QVERIFY(host->olderHost());
        QCOMPARE(host->format(), QString("auto"));
        QVERIFY(!host->setFormat("opus"));
        QCOMPARE(host->format(), QString("auto"));
    }

    void anOldHostOffersNoDolby()
    {
        auto host = make();
        QVERIFY(host->load());
        QVERIFY(!host->formats().has_value());
        // The PC offers the host's own four; one chosen on another player stays.
        QCOMPARE(HostSettings::formatChoices("auto"), QStringList({"auto", "flac", "opus", "pcm"}));
        QCOMPARE(HostSettings::formatChoices("ac3"), QStringList({"auto", "flac", "opus", "pcm", "ac3"}));
        QCOMPARE(HostSettings::formatChoices("dts"), QStringList({"auto", "flac", "opus", "pcm"}));
        // Unknown families in the host's list are ignored.
        QJsonObject o;
        Json::parseObject("{\"formats\":[\"pcm\",\"dts\",\"ac3\"]}", &o);
        QCOMPARE(PlayTogether::Settings::fromJson(o).formats, std::optional<QStringList>(QStringList({"pcm", "ac3"})));
    }

    void ac3PostsToTheHost()
    {
        m_Server->setSettingsFormats(QStringList({"auto", "flac", "opus", "pcm", "ac3", "eac3"}));
        auto host = make();
        QVERIFY(host->load());
        QVERIFY(host->setFormat("ac3"));
        QCOMPARE(m_Server->settingsPosts().value(0), QString("{\"format\":\"ac3\"}"));
        QCOMPARE(m_Server->settingsFormat(), QString("ac3"));
        QCOMPARE(host->format(), QString("ac3"));
        QVERIFY(host->setFormat("eac3"));
        QCOMPARE(host->format(), QString("eac3"));
        QVERIFY(!host->setFormat("dts"));
        QCOMPARE(m_Server->settingsPosts().size(), 2);
    }

    void theStatusRowIsEmptyWithNoStream() { QCOMPARE(HostSettings::streamStatus(), QString()); }

    void nothingPairedIsOffline()
    {
        auto host = make(false);
        QVERIFY(!host->load());
        QVERIFY(!host->online());
        QVERIFY(!host->setSynced(false));
        QVERIFY(!host->setOffset("other", 5));
        QCOMPARE(m_Server->settingsPosts().size(), 0);
    }

    void aHostThatDoesNotAnswerIsOffline()
    {
        m_Server->settingsFails = true;
        auto host = make();
        QVERIFY(host->load());          // GET is served
        QVERIFY(!host->setSynced(false)); // the POST is a 500
        QVERIFY(!host->online());
    }

    void aStrmQtWithoutTheSettingsEndpointIsOlderNotOffline()
    {
        m_Server->noSettings = true;
        auto host = make();
        QVERIFY(!host->load());
        QVERIFY(!host->online());
        QVERIFY(host->olderHost());
        QVERIFY(!host->setSynced(false));
        QVERIFY(host->olderHost());
    }

    void offlineIsNotAnOlderHost()
    {
        QVERIFY(!make(false)->olderHost());
        auto host = make();
        m_Server.reset();
        QVERIFY(!host->load());
        QVERIFY(!host->olderHost());
    }

    void aNewerAnswerClearsOlderHost()
    {
        m_Server->noSettings = true;
        auto host = make();
        host->load();
        m_Server->noSettings = false;
        QVERIFY(host->load());
        QVERIFY(!host->olderHost());
    }

    void calibratedTextIsLocalised()
    {
        const QTimeZone utc(QTimeZone::UTC);
        QCOMPARE(text("2026-11-19T14:03:22Z", "en_GB", utc), QString("calibrated 19 Nov 2026"));
        QCOMPARE(text("2026-11-19T14:03:22Z", "en_US", utc), QString("calibrated Nov 19, 2026"));
        // Shown in the player's own zone.
        QCOMPARE(text("2026-11-19T23:30:00.250Z", "en_GB", QTimeZone(2 * 3600)), QString("calibrated 20 Nov 2026"));
        QCOMPARE(text("2026-11-20T01:30:00+02:00", "en_GB", utc), QString("calibrated 19 Nov 2026"));
    }

    void noStampNoText()
    {
        const QTimeZone utc(QTimeZone::UTC);
        QCOMPARE(text(QString(), "en_GB", utc), QString());
        QCOMPARE(text("", "en_GB", utc), QString());
        QCOMPARE(text("yesterday", "en_GB", utc), QString());
        QCOMPARE(text("2026-13-45T99:00:00Z", "en_GB", utc), QString());
        QCOMPARE(text("2026-11-19", "en_GB", utc), QString());
        for (const char* json : {"null", "{}", "{\"xyz\":{\"at\":\"2026-11-19T14:03:22Z\"}}", "{\"hdmi\":{\"at\":42}}",
                                 "{\"hdmi\":{\"at\":\"junk\"}}", "[]"}) {
            m_Server->setSettingsCalibrated(json);
            auto host = make();
            QVERIFY(host->load());
            QVERIFY2(text(host->calibratedAt("hdmi"), "en_GB", utc).isEmpty(), json);
        }
    }

    void aStreamingTvStillShowsItsDate()
    {
        m_Server->setSettingsCalibrated("{\"hdmi\":{\"ms\":12,\"at\":\"2026-11-19T14:03:22Z\"}}");
        m_Server->setSyncAnswer(
                "{\"delayMs\":0,\"settings\":{\"synced\":true,\"offsets\":{\"hdmi\":12},\"migrated\":true,"
                "\"calibrated\":{\"hdmi\":{\"ms\":12,\"at\":\"2026-11-19T14:03:22Z\"}}}}");
        m_Together = std::make_shared<PlayTogether>(
                "127.0.0.1", m_Server->port(), m_Fingerprint, m_Token, [] { return 0; }, [] { return 0LL; });
        QVERIFY(m_Together->tick());
        QVERIFY(m_Together->hasSettings());
        auto host = make();
        QVERIFY(host->load());
        QCOMPARE(host->calibratedAt("hdmi"), QString("2026-11-19T14:03:22Z"));
        QCOMPARE(host->offsetMs("hdmi"), 12);
        // The settings endpoint gone: the last known date is kept.
        m_Server->noSettings = true;
        QVERIFY(host->load());
        QCOMPARE(host->calibratedAt("hdmi"), QString("2026-11-19T14:03:22Z"));
    }

    void aStreamingTvKeepsTheDateTheHostLastGave()
    {
        // The stream's answer carries no date; only the settings endpoint does.
        m_Server->setSettingsCalibrated("{\"hdmi\":{\"at\":\"2026-11-19T14:03:22Z\"}}");
        m_Server->setSyncAnswer("{\"delayMs\":0,\"settings\":{\"synced\":true,\"offsets\":{\"hdmi\":12},\"migrated\":true}}");
        m_Together = std::make_shared<PlayTogether>(
                "127.0.0.1", m_Server->port(), m_Fingerprint, m_Token, [] { return 0; }, [] { return 0LL; });
        QVERIFY(m_Together->tick());
        auto host = make();
        QVERIFY(host->load());
        QCOMPARE(host->calibratedAt("hdmi"), QString("2026-11-19T14:03:22Z"));
        m_Server->noSettings = true;
        QVERIFY(host->load());
        QCOMPARE(host->calibratedAt("hdmi"), QString("2026-11-19T14:03:22Z"));
    }

    void whatTheControllerLearnsLaterIsUsed()
    {
        // Made once for the pairing, before any stream: what changes after
        // (a stream starting, the route it played to) is read when asked.
        auto live = std::make_shared<HostSettings::Live>();
        live->setRoute("hdmi");
        auto host = HostSettings::forLive("127.0.0.1", m_Server->port(), m_Fingerprint, m_Token, live);
        QCOMPARE(host->route(), QString("hdmi"));
        live->setRoute("bt");
        QCOMPARE(host->route(), QString("bt"));
        QVERIFY(host->load());
        QVERIFY(host->setOffset(host->route(), 40));
        QCOMPARE(m_Server->settingsPosts().value(0), QString("{\"route\":\"bt\",\"offsetMs\":40}"));

        m_Server->setSyncAnswer("{\"delayMs\":0,\"settings\":{\"synced\":true,\"offsets\":{\"hdmi\":12},\"migrated\":true}}");
        auto together = std::make_shared<PlayTogether>(
                "127.0.0.1", m_Server->port(), m_Fingerprint, m_Token, [] { return 0; }, [] { return 0LL; });
        QVERIFY(together->tick());
        live->setTogether(together);
        QCOMPARE(host->route(), together->route());
        QVERIFY(host->load());
        QCOMPARE(host->offsetMs("hdmi"), 12);
        // Held weakly: the stream's end frees it, and the route is the saved one again.
        live->setTogether(nullptr);
        together.reset();
        QCOMPARE(host->route(), QString("bt"));
    }

    void aStreamingTvEditsThroughItsStream()
    {
        m_Server->setSyncAnswer("{\"delayMs\":0,\"settings\":{\"synced\":true,\"offsets\":{\"hdmi\":12},\"migrated\":true}}");
        m_Together = std::make_shared<PlayTogether>(
                "127.0.0.1", m_Server->port(), m_Fingerprint, m_Token, [] { return 0; }, [] { return 0LL; });
        QVERIFY(m_Together->tick());
        auto host = make();
        // The route is the stream's (it has reported none yet: other).
        QCOMPARE(host->route(), m_Together->route());
        QVERIFY(host->setOffset("hdmi", 30));
        QCOMPARE(m_Together->offsetMsFor("hdmi"), 30);
        QCOMPARE(host->offsetMs("hdmi"), 30);
    }
};

int runHostSettingsTests(int argc, char** argv)
{
    HostSettingsTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_hostsettings.moc"
