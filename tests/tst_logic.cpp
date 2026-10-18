#include "backoff.h"
#include "certpin.h"
#include "firstrun.h"
#include "hostmove.h"
#include "hoststream.h"
#include "json.h"
#include "prefs.h"
#include "streampreset.h"
#include "strmqtclient.h"
#include "sunshinevouch.h"

#include <QFile>
#include <QTemporaryDir>
#include <QTest>

using namespace StrmQt;

namespace {

const QString kCert = QString(64, 'a');
const QString kOther = QString(64, 'b');

DiscoveredHost host(const QString& address, int sunshine, const QString& fingerprint = kCert,
                    const QString& name = "StrmQt")
{
    DiscoveredHost h;
    h.address = address;
    h.name = name;
    h.remotePort = 8338;
    h.sunshinePort = sunshine;
    h.fingerprint = fingerprint;
    return h;
}

Vouch vouch(Vouch::Kind kind, const QString& fingerprint = QString())
{
    Vouch v;
    v.kind = kind;
    v.fingerprint = fingerprint;
    return v;
}

HostStream stream(std::optional<int> w, std::optional<int> h, std::optional<int> fps, std::optional<int> kbps,
                  QString codec = QString(), QString audio = QString())
{
    HostStream s;
    s.width = w;
    s.height = h;
    s.fps = fps;
    s.bitrateKbps = kbps;
    s.codec = codec;
    s.audio = audio;
    return s;
}

// Decodes everything but the listed codecs, and nothing above `maxHeight` or `maxFps`.
StreamPreset::Decoders decoders(QStringList refused = {}, int maxHeight = 4320, int maxFps = 240)
{
    return [refused, maxHeight, maxFps](const QString& codec, int, int height, int fps) {
        return !refused.contains(codec) && height <= maxHeight && fps <= maxFps;
    };
}

}

class LogicTest : public QObject
{
    Q_OBJECT

private slots:
    // HostMove

    void aHostWhereItWasPairedHasNotMoved()
    {
        QVERIFY(HostMove::follow("10.0.0.2", 8335, kCert, {host("10.0.0.2", 8335)}).isNull());
    }

    void aNewPortIsFollowed()
    {
        DiscoveredHost moved = HostMove::follow("10.0.0.2", 48989, kCert, {host("10.0.0.2", 8335)});
        QCOMPARE(moved.sunshinePort, 8335);
    }

    void aNewPortAtTheSameAddressBeatsANewAddress()
    {
        DiscoveredHost moved = HostMove::follow("10.0.0.2", 48989, kCert,
                                                {host("10.0.0.9", 8335), host("10.0.0.2", 8435)});
        QCOMPARE(moved.address, QString("10.0.0.2"));
        QCOMPARE(moved.sunshinePort, 8435);
    }

    void onlyThePairedStrmQtIsFollowed()
    {
        QVERIFY(HostMove::follow("10.0.0.2", 48989, kCert, {host("10.0.0.2", 8335, kOther)}).isNull());
        QVERIFY(HostMove::follow("10.0.0.2", 48989, kCert, {host("10.0.0.2", 0)}).isNull());
        QVERIFY(HostMove::follow("10.0.0.2", 48989, QString(), {host("10.0.0.2", 8335)}).isNull());
        QVERIFY(HostMove::follow("10.0.0.2", 48989, kCert, {}).isNull());
    }

    // SunshineVouch

    void vouchingDecidesTheLaunch()
    {
        using L = SunshineVouch::Launch;
        QCOMPARE(SunshineVouch::atLaunch(kCert, kCert), L::Stream);
        QCOMPARE(SunshineVouch::atLaunch(kCert, kOther), L::NotStrmQt);
        QCOMPARE(SunshineVouch::atLaunch(QString(), kCert), L::Ask);
        QCOMPARE(SunshineVouch::atLaunch(kCert, QString()), L::NotStrmQt);

        QCOMPARE(SunshineVouch::afterAsking(vouch(Vouch::Vouched, kCert), kCert), L::Stream);
        QCOMPARE(SunshineVouch::afterAsking(vouch(Vouch::Vouched, kCert), kOther), L::NotStrmQt);
        QCOMPARE(SunshineVouch::afterAsking(vouch(Vouch::None), kCert), L::Unvouched);
        QCOMPARE(SunshineVouch::afterAsking(vouch(Vouch::Unpaired), kCert), L::Unpaired);
        QCOMPARE(SunshineVouch::afterAsking(vouch(Vouch::CertChanged), kCert), L::CertChanged);
        QCOMPARE(SunshineVouch::afterAsking(vouch(Vouch::Unreachable), kCert), L::Retry);
    }

    void aStoredVouchStandsUnlessStrmQtNamesAnother()
    {
        using L = SunshineVouch::Launch;
        QCOMPARE(SunshineVouch::atEveryLaunch(kCert, vouch(Vouch::Vouched, kOther), kCert), L::NotStrmQt);
        QCOMPARE(SunshineVouch::atEveryLaunch(kCert, vouch(Vouch::Unreachable), kCert), L::Stream);
        QCOMPARE(SunshineVouch::atEveryLaunch(kCert, vouch(Vouch::Unpaired), kCert), L::Stream);
        QCOMPARE(SunshineVouch::atEveryLaunch(kCert, vouch(Vouch::None), kOther), L::NotStrmQt);
        QCOMPARE(SunshineVouch::atEveryLaunch(QString(), vouch(Vouch::Vouched, kCert), kCert), L::Stream);
        QCOMPARE(SunshineVouch::atEveryLaunch(QString(), vouch(Vouch::None), kCert), L::Unvouched);
    }

    // FirstRun

    void launchDecisions()
    {
        using L = FirstRun::Launch;
        QCOMPARE(FirstRun::onLaunch(true, true, true), L::PairAgain);
        QCOMPARE(FirstRun::onLaunch(false, false, true), L::FirstRun);
        QCOMPARE(FirstRun::onLaunch(false, true, true), L::Connect);
        QCOMPARE(FirstRun::onLaunch(false, true, false), L::Menu);
    }

    void oneUsableHostIsPairedWithByItself()
    {
        FirstRun::Decision d = FirstRun::afterSearch({host("10.0.0.2", 8335), host("10.0.0.3", 0)}, 1, false, true,
                                                     DiscoveredHost(), false);
        QCOMPARE(d.screen, FirstRun::Screen::Code);
        QCOMPARE(d.pairWith.address, QString("10.0.0.2"));

        d = FirstRun::afterSearch({host("10.0.0.2", 8335)}, 1, false, false, DiscoveredHost(), false);
        QCOMPARE(d.screen, FirstRun::Screen::Choose);
    }

    void severalHostsAreChosenFrom()
    {
        FirstRun::Decision d = FirstRun::afterSearch({host("10.0.0.2", 8335), host("10.0.0.3", 8335)}, 1, false,
                                                     true, DiscoveredHost(), false);
        QCOMPARE(d.screen, FirstRun::Screen::Choose);
        QList<DiscoveredHost> list = FirstRun::forChooser({host("10.0.0.2", 8335), host("10.0.0.3", 8335),
                                                           host("10.0.0.4", 0)}, "10.0.0.3");
        QCOMPARE(list.size(), 2);
        QCOMPARE(list[0].address, QString("10.0.0.3"));
        QVERIFY(FirstRun::needsAddress(list[0], list));
        list[1].name = "Den";
        QVERIFY(!FirstRun::needsAddress(list[0], list));
    }

    void nothingFoundSearchesAgainThenSaysSo()
    {
        FirstRun::Decision d = FirstRun::afterSearch({}, 1, false, true, DiscoveredHost(), false);
        QCOMPARE(d.screen, FirstRun::Screen::Searching);
        QVERIFY(d.searchAgain);
        d = FirstRun::afterSearch({}, FirstRun::kSearchesBeforeNotFound, false, true, DiscoveredHost(), false);
        QCOMPARE(d.screen, FirstRun::Screen::NotFound);
        QVERIFY(!d.noStreamingHost);
        d = FirstRun::afterSearch({host("10.0.0.3", 0)}, 1, true, true, DiscoveredHost(), false);
        QCOMPARE(d.screen, FirstRun::Screen::NotFound);
        QVERIFY(d.noStreamingHost);
    }

    void pairAgainUsesTheStoredHostAtItsNewPorts()
    {
        DiscoveredHost stored = host("10.0.0.2", 48989);
        FirstRun::Decision d = FirstRun::afterSearch({host("10.0.0.2", 8335)}, 1, false, true, stored, true);
        QCOMPARE(d.screen, FirstRun::Screen::Code);
        QCOMPARE(d.pairWith.sunshinePort, 8335);
        d = FirstRun::afterSearch({}, 1, false, true, stored, true);
        QCOMPARE(d.pairWith.sunshinePort, 48989);
    }

    void ticksAndTrouble()
    {
        using S = OneCodePairing::StreamState;
        using R = OneCodePairing::RemoteState;
        QCOMPARE(FirstRun::step(std::optional<S>(S::Paired)), FirstRun::Step::Done);
        QCOMPARE(FirstRun::step(std::optional<S>(S::SessionPending)), FirstRun::Step::Waiting);
        QCOMPARE(FirstRun::step(std::optional<S>(S::WrongPin)), FirstRun::Step::Trouble);
        QCOMPARE(FirstRun::step(std::optional<R>(R::LockedOut)), FirstRun::Step::Trouble);
        QCOMPARE(FirstRun::step(std::optional<R>()), FirstRun::Step::Waiting);
        QCOMPARE(FirstRun::trouble(S::WrongPin, R::LockedOut), FirstRun::Trouble::LockedOut);
        QCOMPARE(FirstRun::trouble(S::Unreachable, R::WrongCode), FirstRun::Trouble::WrongCode);
        QCOMPARE(FirstRun::trouble(S::Unreachable, R::Waiting), FirstRun::Trouble::Unreachable);
        QCOMPARE(FirstRun::trouble(S::Refused, R::Waiting), FirstRun::Trouble::Refused);
        QCOMPARE(FirstRun::trouble(S::Waiting, R::Waiting), FirstRun::Trouble::None);
    }

    // HostStream

    void readsTheStreamStrmQtSets()
    {
        auto s = HostStream::fromAnswer("{\"stream\":{\"width\":3840,\"height\":2160,\"fps\":60,"
                                        "\"bitrateKbps\":40000,\"codec\":\"HEVC\",\"audio\":51}}");
        QVERIFY(s);
        QCOMPARE(*s->width, 3840);
        QCOMPARE(*s->height, 2160);
        QCOMPARE(*s->fps, 60);
        QCOMPARE(*s->bitrateKbps, 40000);
        QCOMPARE(s->codec, QString("hevc"));
        QCOMPARE(s->audio, QString("51"));
    }

    void nonsenseInTheStreamIsLeftUnset()
    {
        auto s = HostStream::fromAnswer("{\"stream\":{\"width\":3000,\"height\":2000,\"fps\":45,"
                                        "\"bitrateKbps\":999999,\"codec\":\"vp9\",\"audio\":\"3\",\"x\":[1]}}");
        QVERIFY(s);
        QVERIFY(!s->width && !s->height && !s->fps && !s->bitrateKbps);
        QVERIFY(s->codec.isEmpty() && s->audio.isEmpty());
        QVERIFY(!HostStream::fromAnswer("{\"name\":\"StrmQt\"}"));
        QVERIFY(!HostStream::fromAnswer("{\"stream\":\"4k\"}"));
        QVERIFY(!HostStream::fromAnswer("not json"));
        auto half = HostStream::fromAnswer("{\"stream\":{\"width\":1920}}");
        QVERIFY(half && !half->width && !half->height);
    }

    // StreamPreset

    void everythingStrmQtSetsIsWritten()
    {
        auto s = StreamPreset::prefsFor(stream(3840, 2160, 30, 40000, "hevc", "71"), HostStream(), decoders());
        QCOMPARE(*s.width, 3840);
        QCOMPARE(*s.height, 2160);
        QCOMPARE(*s.fps, 30);
        QCOMPARE(*s.bitrateKbps, 40000);
        QCOMPARE(s.codec, QString("hevc"));
        QCOMPARE(s.audio, QString("71"));
        QVERIFY(!s.hdr);
        QVERIFY(s.framePacing);
    }

    void whatStrmQtLeavesOutStaysAsItIs()
    {
        auto s = StreamPreset::prefsFor(stream({}, {}, {}, {}), stream(1920, 1080, 60, 20000), decoders());
        QVERIFY(!s.width && !s.fps && !s.bitrateKbps);
        QVERIFY(s.codec.isEmpty() && s.audio.isEmpty());
    }

    void autoIsLeftToMoonlight()
    {
        auto s = StreamPreset::prefsFor(stream(1920, 1080, 30, 15000, "auto"), HostStream(), decoders({"auto"}));
        // Nothing decodes "auto": the safe fallback, still automatic.
        QCOMPARE(s.codec, QString("auto"));
        s = StreamPreset::prefsFor(stream(1920, 1080, 30, 15000, "auto"), HostStream(), decoders());
        QCOMPARE(s.codec, QString("auto"));
        QCOMPARE(*s.width, 1920);
    }

    void av1FallsBackToHevcThenH264()
    {
        auto s = StreamPreset::prefsFor(stream(3840, 2160, 30, 40000, "av1"), HostStream(), decoders({"av1"}));
        QCOMPARE(s.codec, QString("hevc"));
        s = StreamPreset::prefsFor(stream(3840, 2160, 30, 40000, "av1"), HostStream(), decoders({"av1", "hevc"}));
        QCOMPARE(s.codec, QString("h264"));
        QCOMPARE(*s.width, 3840);
        QCOMPARE(*s.bitrateKbps, 40000);
    }

    void sixtyFallsBackToThirtyBeforeTheSize()
    {
        auto s = StreamPreset::prefsFor(stream(3840, 2160, 60, 80000, "hevc"), HostStream(), decoders({}, 2160, 30));
        QCOMPARE(*s.width, 3840);
        QCOMPARE(*s.fps, 30);
        QCOMPARE(*s.bitrateKbps, 40000);
    }

    void theNextSmallerSizeComesFirstAndCapsTheBitrate()
    {
        auto s = StreamPreset::prefsFor(stream(3840, 2160, 30, 40000, "hevc"), HostStream(), decoders({}, 1440));
        QCOMPARE(*s.height, 1440);
        QCOMPARE(*s.bitrateKbps, 25000);
        s = StreamPreset::prefsFor(stream(3840, 2160, 30, 8000, "hevc"), HostStream(), decoders({}, 1080));
        QCOMPARE(*s.height, 1080);
        QCOMPARE(*s.bitrateKbps, 8000);
    }

    void whenNothingDecodesMoonlightPicksAt1080pAtMost()
    {
        auto none = [](const QString&, int, int, int) { return false; };
        auto s = StreamPreset::prefsFor(stream(3840, 2160, 30, 40000, "hevc"), HostStream(), none);
        QCOMPARE(*s.height, 1080);
        QCOMPARE(s.codec, QString("auto"));
        QCOMPARE(*s.bitrateKbps, 15000);
    }

    void theBitrateCapIsStrmQts()
    {
        QCOMPARE(StreamPreset::automaticBitrate(2160, 30), 40000);
        QCOMPARE(StreamPreset::automaticBitrate(2160, 60), 60000);
        QCOMPARE(StreamPreset::automaticBitrate(1440, 30), 25000);
        QCOMPARE(StreamPreset::automaticBitrate(1080, 30), 15000);
        QCOMPARE(StreamPreset::automaticBitrate(1080, 60), 22500);
        QCOMPARE(StreamPreset::automaticBitrate(720, 30), 8000);
    }

    // Backoff

    void backoffGrowsThenGivesUp()
    {
        Backoff backoff;
        QList<long long> delays;
        long long d;
        while ((d = backoff.nextDelayMs()) >= 0) {
            delays << d;
        }
        QCOMPARE(delays, (QList<long long>{1000, 2000, 4000, 8000, 15000, 30000}));
        backoff.reset();
        QCOMPARE(backoff.nextDelayMs(), 1000LL);
    }

    // Small pieces

    void jsonEscaping()
    {
        QCOMPARE(Json::quote("a\"b\\c\n"), QByteArray("\"a\\\"b\\\\c\\u000a\""));
        QCOMPARE(Json::quote(QString::fromUtf8("é")), QByteArray("\"\xc3\xa9\""));
    }

    void deviceNamesAreTidied()
    {
        QCOMPARE(StrmQtClient::deviceHeader("  Mike's\tdesktop \n"), QString("Mike's desktop"));
        QCOMPARE(StrmQtClient::deviceHeader(""), QString("StrmLight"));
        QCOMPARE(StrmQtClient::deviceHeader(QString(50, 'x')).size(), 40);
    }

    void codesAreFourDigits()
    {
        std::mt19937 random(7);
        for (int i = 0; i < 200; i++) {
            QString code = StrmQtClient::newPairingCode(random);
            QCOMPARE(code.size(), 4);
            bool ok = false;
            code.toInt(&ok);
            QVERIFY(ok);
        }
    }

    void syncReports()
    {
        QCOMPARE(StrmQtClient::syncReport(-1, false), QByteArray("{\"picture\":false}"));
        QCOMPARE(StrmQtClient::syncReport(42.24, true), QByteArray("{\"picture\":true,\"latencyMs\":42.2}"));
    }

    // Prefs

    void prefsKeepThePairingAndTheTokenPrivate()
    {
        QTemporaryDir dir;
        QSettings settings(dir.filePath("strmlight.conf"), QSettings::IniFormat);
        Prefs prefs(&settings);
        QVERIFY(prefs.connectOnLaunch());
        QVERIFY(!prefs.remotePaired());
        prefs.setRemotePairing("10.0.0.2", 8338, "tok", kCert.toUpper());
        QVERIFY(prefs.remotePaired());
        QCOMPARE(prefs.certFingerprint(), kCert);
        QFileDevice::Permissions permissions = QFile::permissions(settings.fileName());
        QVERIFY(!(permissions & (QFileDevice::ReadGroup | QFileDevice::ReadOther)));
        prefs.forgetToken();
        QVERIFY(prefs.remoteNeedsPairing());
        prefs.setRemotePairing("10.0.0.2", 8338, QString(), kCert);
        QVERIFY2(prefs.remotePaired(), "StrmQt asks for no pairing");
        prefs.setSoundOffsetMs(900);
        QCOMPARE(prefs.soundOffsetMs(), 500);
        prefs.setSoundOffsetMs(-90);
        QCOMPARE(prefs.soundOffsetMs(), -50);
        prefs.forgetPairing();
        QVERIFY(prefs.remoteHost().isEmpty());
        QVERIFY(prefs.storedHost().isNull());
    }
};

int runLogicTests(int argc, char** argv)
{
    LogicTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_logic.moc"
