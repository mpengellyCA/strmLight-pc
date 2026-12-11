// Subscribing to the host's own sound (POST /api/strmlight/audio): the
// request, the answer, whether it is what was asked for, and the re-asks.
// Ported from Android's StrmQtAudioTest (the subscribe parts) and the
// non-passthrough OutputCapsTest (58811a9d), with the PC's fixed Can.
#include "audiosubscribe.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QTest>

using namespace StrmQt;
using namespace StrmQt::audio;

namespace {

Can can(std::set<QString> formats, std::set<int> rates, int channels)
{
    Can c;
    c.formats = std::move(formats);
    c.rates = std::move(rates);
    c.maxChannels = channels;
    return c;
}

Answer session(int rate, int blockFrames)
{
    Answer a;
    a.format = Format::Pcm16;
    a.formatName = "pcm16";
    a.rate = rate;
    a.channels = 2;
    a.blockFrames = blockFrames;
    return a;
}

QJsonObject json(const QByteArray& text)
{
    return QJsonDocument::fromJson(text).object();
}

const QByteArray kAnswer = R"({"blockFrames":480,"channels":2,"clockId":"00000000000000ab","format":"flac24",)"
                           R"("key":"AAECAwQFBgcICQoLDA0ODw==","port":8340,"rate":48000,"salt":7,"session":42})";

// kAnswer with one key replaced (or removed, for an undefined value).
QJsonObject with(const QString& key, const QJsonValue& value)
{
    QJsonObject o = json(kAnswer);
    if (value.isUndefined()) {
        o.remove(key);
    } else {
        o.insert(key, value);
    }
    return o;
}

StrmQtClient::SyncAnswer answered(int status, const QByteArray& body)
{
    StrmQtClient::SyncAnswer a;
    a.status = status;
    a.unknown = status == 404;
    a.ok = status == 200;
    a.body = a.ok ? body : QByteArray();
    return a;
}

} // namespace

class AudioSubscribeTest : public QObject
{
    Q_OBJECT

private slots:
    void thePcAsksForWhatItDecodes()
    {
        // Every format AudioDecoder takes, at the sink's rate, in stereo, with chirps; "auto",
        // so the host's own setting for this player decides (brief (d) 6).
        QCOMPARE(request(Can::pc()),
                 QByteArray(R"({"can":{"formats":["flac16","flac24","opus","pcm16","pcm24"],"rates":[48000],)"
                            R"("channels":2,"chirp":1},"format":"auto"})"));
        // Android's test-pinned form: formats and rates sorted, whatever order they came in.
        const Can android = can({"pcm16", "opus"}, {48000, 44100}, 3);
        QCOMPARE(request(android),
                 QByteArray(R"({"can":{"formats":["opus","pcm16"],"rates":[44100,48000],"channels":3,"chirp":1},"format":"auto"})"));
        Can quiet = Can::pc();
        quiet.chirp = false;
        QVERIFY(!request(quiet).contains("chirp"));
    }

    void anAnswerIsParsed()
    {
        const std::optional<Answer> a = parse(json(kAnswer));
        QVERIFY(a);
        QCOMPARE(a->session, quint32(42));
        QCOMPARE(a->key.key, QByteArray::fromHex("000102030405060708090a0b0c0d0e0f"));
        QCOMPARE(a->key.salt, quint32(7));
        QCOMPARE(a->format, Format::Flac24);
        QCOMPARE(a->formatName, QString("flac24"));
        QCOMPARE(a->rate, 48000);
        QCOMPARE(a->channels, 2);
        QCOMPARE(a->blockFrames, 480);
        QCOMPARE(a->port, quint16(8340));
        QCOMPARE(a->clockId, std::optional<quint64>(0xab));
        // The host's extremes: a session and salt of a full u32, a clock id with the top bit.
        const auto big = parse(with("session", 4294967295.0));
        QVERIFY(big);
        QCOMPARE(big->session, quint32(4294967295u));
        QCOMPARE(parse(with("salt", 4294967295.0))->key.salt, quint32(4294967295u));
        QCOMPARE(parse(with("clockId", "ffffffffffffffff"))->clockId, std::optional<quint64>(~quint64(0)));
        // An unreadable clock id is "not checked", not a refusal.
        QVERIFY(parse(with("clockId", "nope")));
        QVERIFY(!parse(with("clockId", "nope"))->clockId);
        QVERIFY(!parse(with("clockId", QJsonValue::Undefined))->clockId);
        for (const char* name : {"pcm16", "pcm24", "flac16", "flac24", "opus"}) {
            QVERIFY2(parse(with("format", name)), name);
        }
    }

    void aBadAnswerIsRefused()
    {
        QVERIFY(!parse(QJsonObject()));
        // A missing or bad field.
        for (const char* key : {"session", "key", "salt", "format", "rate", "channels", "blockFrames", "port"}) {
            QVERIFY2(!parse(with(key, QJsonValue::Undefined)), key);
        }
        // Numbers are numbers, whole and in range: not text, as the host never sends them so.
        QVERIFY(!parse(with("session", "42")));
        QVERIFY(!parse(with("session", 42.5)));
        QVERIFY(!parse(with("session", 4294967296.0)));
        QVERIFY(!parse(with("session", -1)));
        QVERIFY(!parse(with("rate", 0)));
        QVERIFY(!parse(with("rate", 768001)));
        QVERIFY(!parse(with("blockFrames", 0)));
        QVERIFY(!parse(with("blockFrames", 5761)));
        QVERIFY(!parse(with("port", 0)));
        QVERIFY(!parse(with("port", 65536)));
        QVERIFY(!parse(with("salt", 4294967296.0)));
        // Two or three channels for PCM, FLAC and Opus.
        QVERIFY(!parse(with("channels", 1)));
        QVERIFY(!parse(with("channels", 6)));
        QVERIFY(parse(with("channels", 3)));
        // A key of 16 bytes, in base64.
        QVERIFY(!parse(with("key", "AAECAwQFBgcICQoLDA0O")));
        QVERIFY(!parse(with("key", "AAECAwQFBgcICQoLDA0ODxA=")));
        QVERIFY(!parse(with("key", "not base64 at all!!!!!!!")));
        QVERIFY(!parse(with("key", 7)));
        // A format this client knows nothing of.
        QVERIFY(!parse(with("format", "mp3")));
        QVERIFY(!parse(with("format", 1)));
    }

    void aSessionIsCheckedAgainstWhatWasAsked()
    {
        const Can c = can({"pcm16", "opus"}, {48000, 44100}, 2);
        QVERIFY(asked(session(48000, 480), c));
        QVERIFY(asked(session(44100, 441), c));
        QVERIFY(!asked(session(96000, 960), c));
        QVERIFY(!asked(session(48000, 960), c));
        QVERIFY(!asked(session(48000, 5760), c));
        QVERIFY(!asked(session(768000, 7680), c));
        QVERIFY(!asked(session(48000, 480), std::nullopt));
        // The PC lists no compressed or passed-through sound: such an answer was not asked for.
        for (const char* name : {"ac3", "eac3", "iec61937"}) {
            const auto a = parse(with("format", name));
            QVERIFY2(!a || !asked(*a, Can::pc()), name);
        }
    }

    void anAnswerWithMoreChannelsOrAnotherFormatIsRefused()
    {
        // The host was reconfigured: what the player did not ask for is not played.
        const Can c = can({"pcm16", "opus"}, {48000}, 2);
        Answer surround = session(48000, 480);
        surround.channels = 3;
        QVERIFY(!asked(surround, c));
        Answer flac = session(48000, 480);
        flac.format = Format::Flac24;
        flac.formatName = "flac24";
        QVERIFY(!asked(flac, c));
        // The PC's own: a 2.1 FLAC answer is refused, a stereo one taken.
        flac.channels = 3;
        QVERIFY(!asked(flac, Can::pc()));
        flac.channels = 2;
        QVERIFY(asked(flac, Can::pc()));
    }

    void theSubscribeAnswersAreSaid()
    {
        const Can c = Can::pc();
        QCOMPARE(outcome(answered(404, {}), c).why, QString("StrmQt is older"));
        QCOMPARE(outcome(answered(0, {}), c).why, QString("StrmQt did not answer"));
        QCOMPARE(outcome(answered(401, {}), c).why, QString("StrmQt did not answer"));
        QCOMPARE(outcome(answered(200, "{\"format\":\"none\",\"why\":\"the host's sound is not running\"}"), c).why,
                 QString("the host's sound is not running"));
        QCOMPARE(outcome(answered(200, R"({"format":"none"})"), c).why, QString("StrmQt sends this PC no sound"));
        QCOMPARE(outcome(answered(200, "{not json"), c).why, QString("StrmQt's answer was not understood"));
        QCOMPARE(outcome(answered(200, "[]"), c).why, QString("StrmQt's answer was not understood"));
        QJsonObject at96 = json(kAnswer);
        at96.insert("rate", 96000);
        at96.insert("blockFrames", 960);
        QCOMPARE(outcome(answered(200, QJsonDocument(at96).toJson()), c).why,
                 QString("StrmQt answered with sound this PC did not ask for"));
        const Subscribed good = outcome(answered(200, kAnswer), c);
        QVERIFY(good.answer);
        QVERIFY(good.why.isEmpty());
        QCOMPARE(good.answer->session, quint32(42));
        QCOMPARE(family("flac24"), QString("FLAC"));
        QCOMPARE(family("opus"), QString("Opus"));
        QCOMPARE(family("pcm16"), QString("PCM"));
    }

    // OutputCaps' re-asks, for what the PC's sink can fail at: only a 2.1 sink (the PC's sink
    // is always float, so there is no deep-format fallback).
    void a2Point1SinkThatFailsAsksForStereoOnce()
    {
        const Can surround = can({"pcm16", "pcm24"}, {48000}, 3);
        const std::optional<Can> stereo = afterFailedSink(surround, 3);
        QVERIFY(stereo);
        QCOMPARE(stereo->maxChannels, 2);
        QCOMPARE(stereo->rates, surround.rates);
        QCOMPARE(stereo->formats, surround.formats);
        QCOMPARE(surround.maxChannels, 3); // the original unchanged
        QVERIFY(!afterFailedSink(*stereo, 2));
        QVERIFY(!afterFailedSink(*stereo, 3));
        QVERIFY(!afterFailedSink(surround, 2)); // a stereo sink failed: nothing less to ask for
        QVERIFY(!afterFailedSink(std::nullopt, 3));
    }

    void aRouteChangeAsksAgainOnlyWhenWhatTheTvTakesDiffers()
    {
        const Can hdmi = can({"flac16", "opus", "pcm16"}, {44100, 48000, 88200, 96000}, 3);
        const Can arc = can({"opus", "pcm16", "flac16"}, {96000, 88200, 48000, 44100}, 3);
        const Can bt = can({"flac16", "opus", "pcm16"}, {44100, 48000}, 2);
        QVERIFY(!differs(hdmi, arc));
        QVERIFY(differs(hdmi, bt));
        QVERIFY(differs(bt, hdmi));
        QVERIFY(differs(hdmi, hdmi.stereoOnly()));
        Can quiet = hdmi;
        quiet.chirp = false;
        QVERIFY(differs(hdmi, quiet));
        QVERIFY(!differs(hdmi, std::nullopt));
        QVERIFY(differs(std::nullopt, hdmi));
    }

    void aSessionFitsARouteThatTakesItsFormatRateAndChannels()
    {
        const Can bt = can({"flac16", "flac24", "opus", "pcm16", "pcm24"}, {44100, 48000}, 2);
        QVERIFY(fits(bt, "flac24", 48000, 2));
        QVERIFY(fits(bt, "opus", 48000, 2));
        QVERIFY(!fits(bt, "flac24", 96000, 2));
        QVERIFY(!fits(bt, "pcm16", 48000, 3));
        QVERIFY(!fits(bt, "ac3", 48000, 2));
        QVERIFY(!fits(std::nullopt, "flac24", 48000, 2));
        QVERIFY(!fits(bt, QString(), 48000, 2));
    }
};

int runAudioSubscribeTests(int argc, char** argv)
{
    AudioSubscribeTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_audiosubscribe.moc"
