#include "audiosubscribe.h"

#include <QJsonArray>
#include <QJsonDocument>

#include <cmath>

namespace StrmQt::audio {

namespace {

// The format byte's names; the index is the byte.
const char* const kFormats[] = {nullptr, "pcm16", "pcm24", "flac16", "flac24", "opus", "ac3", "eac3", "iec61937"};
constexpr int kMaxFrames = 5760; // Opus 120 ms, the most one block may decode to

// v as a whole number in [lo, hi], or lo - 1: a JSON number only, never text.
qint64 whole(const QJsonValue& v, qint64 lo, qint64 hi)
{
    if (!v.isDouble()) {
        return lo - 1;
    }
    const double d = v.toDouble();
    if (d != std::floor(d) || d < double(lo) || d > double(hi)) {
        return lo - 1;
    }
    return qint64(d);
}

int formatIndex(const QString& name)
{
    for (int i = 1; i < int(std::size(kFormats)); i++) {
        if (name == QLatin1String(kFormats[i])) {
            return i;
        }
    }
    return 0;
}

} // namespace

Can Can::pc()
{
    Can can;
    can.formats = {"flac16", "flac24", "opus", "pcm16", "pcm24"};
    can.rates = {48000};
    can.maxChannels = 2;
    can.chirp = true;
    return can;
}

Can Can::stereoOnly() const
{
    Can c = *this;
    c.maxChannels = std::min(c.maxChannels, 2);
    return c;
}

QJsonObject Can::toJson() const
{
    QJsonArray f, r;
    for (const QString& s : formats) {
        f.append(s);
    }
    for (int rate : rates) {
        r.append(rate);
    }
    QJsonObject o{{"formats", f}, {"rates", r}, {"channels", maxChannels}};
    if (chirp) {
        o.insert("chirp", 1);
    }
    return o;
}

QByteArray request(const Can& can, const QString& format)
{
    // Keys in Android's order (QJsonObject would sort them), compact; the host reads either.
    auto compact = [](const QJsonArray& a) { return QJsonDocument(a).toJson(QJsonDocument::Compact); };
    QJsonArray f, r;
    for (const QString& s : can.formats) {
        f.append(s);
    }
    for (int rate : can.rates) {
        r.append(rate);
    }
    // ["auto"] less its brackets: the format as a JSON string, escaped.
    const QByteArray formatJson = compact(QJsonArray{format}).mid(1).chopped(1);
    return "{\"can\":{\"formats\":" + compact(f) + ",\"rates\":" + compact(r)
            + ",\"channels\":" + QByteArray::number(can.maxChannels) + (can.chirp ? ",\"chirp\":1" : "")
            + "},\"format\":" + formatJson + "}";
}

std::optional<Answer> parse(const QJsonObject& a)
{
    Answer s;
    const int format = a.value("format").isString() ? formatIndex(a.value("format").toString()) : 0;
    if (format == 0) {
        return std::nullopt;
    }
    s.format = Format(format);
    s.formatName = QLatin1String(kFormats[format]);
    const qint64 session = whole(a.value("session"), 0, 0xffffffffLL);
    const qint64 salt = whole(a.value("salt"), std::numeric_limits<qint32>::min(), 0xffffffffLL);
    const qint64 rate = whole(a.value("rate"), 1, 768000);
    const qint64 port = whole(a.value("port"), 1, 65535);
    if (session < 0 || salt < std::numeric_limits<qint32>::min() || rate < 1 || port < 1) {
        return std::nullopt;
    }
    if (!a.value("key").isString()) {
        return std::nullopt;
    }
    const auto key = QByteArray::fromBase64Encoding(a.value("key").toString().toLatin1(),
                                                   QByteArray::AbortOnBase64DecodingErrors);
    if (!key || key.decoded.size() != 16) {
        return std::nullopt;
    }
    s.session = quint32(session);
    s.key.key = key.decoded;
    s.key.salt = quint32(salt);
    s.rate = int(rate);
    s.port = quint16(port);
    if (format <= 5) {
        const qint64 channels = whole(a.value("channels"), 2, 3);
        const qint64 blockFrames = whole(a.value("blockFrames"), 1, kMaxFrames);
        if (channels < 2 || blockFrames < 1) {
            return std::nullopt;
        }
        s.channels = int(channels);
        s.blockFrames = int(blockFrames);
    }
    if (a.value("clockId").isString()) {
        bool ok = false;
        const quint64 id = a.value("clockId").toString().toULongLong(&ok, 16);
        if (ok) {
            s.clockId = id;
        }
    }
    return s;
}

bool asked(const Answer& s, const std::optional<Can>& can)
{
    const int format = int(s.format);
    // Beyond Android: the channels and format too. Android's Can may list 2.1, the PC's never does, and
    // its writer lays the host's sound into a stereo sink (a reconfigured host's 2.1 is refused, not cut).
    return can && format >= 1 && format <= 5 && can->rates.count(s.rate) != 0 && s.blockFrames == s.rate / 100
           && s.channels <= can->maxChannels && can->formats.count(s.formatName) != 0;
}

QString family(const QString& formatName)
{
    if (formatName.startsWith("flac")) {
        return QStringLiteral("FLAC");
    }
    if (formatName == "opus") {
        return QStringLiteral("Opus");
    }
    if (formatName == "iec61937") {
        return QStringLiteral("passthrough");
    }
    return QStringLiteral("PCM");
}

Subscribed outcome(const StrmQtClient::SyncAnswer& reply, const Can& can)
{
    Subscribed out;
    if (reply.unknown) {
        out.why = QStringLiteral("StrmQt is older");
        return out;
    }
    if (!reply.ok) {
        out.why = QStringLiteral("StrmQt did not answer");
        return out;
    }
    QJsonParseError error;
    const QJsonDocument doc = QJsonDocument::fromJson(reply.body, &error);
    if (error.error != QJsonParseError::NoError || !doc.isObject()) {
        out.why = QStringLiteral("StrmQt's answer was not understood");
        return out;
    }
    const QJsonObject a = doc.object();
    if (a.value("format") == QJsonValue("none")) {
        out.why = a.value("why").isString() ? a.value("why").toString() : QStringLiteral("StrmQt sends this PC no sound");
        return out;
    }
    const std::optional<Answer> s = parse(a);
    if (!s) {
        out.why = QStringLiteral("StrmQt's answer was not understood");
        return out;
    }
    if (!asked(*s, can)) {
        // Not greeted, so the host lets the session expire.
        out.why = QStringLiteral("StrmQt answered with sound this PC did not ask for");
        return out;
    }
    out.answer = s;
    return out;
}

std::optional<Can> afterFailedSink(const std::optional<Can>& subscribed, int channels)
{
    if (subscribed && channels > 2 && subscribed->maxChannels > 2) {
        return subscribed->stereoOnly();
    }
    return std::nullopt;
}

bool differs(const std::optional<Can>& subscribed, const std::optional<Can>& routed)
{
    if (!routed) {
        return false;
    }
    return !subscribed || !(*subscribed == *routed);
}

bool fits(const std::optional<Can>& can, const QString& formatName, int rate, int channels)
{
    return can && !formatName.isEmpty() && can->formats.count(formatName) != 0 && can->rates.count(rate) != 0
            && channels <= can->maxChannels;
}

}
