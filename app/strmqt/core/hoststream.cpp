#include "hoststream.h"
#include "json.h"

#include <QJsonObject>

namespace StrmQt {

namespace {
const int kResolutions[][2] = {{3840, 2160}, {2560, 1440}, {1920, 1080}, {1280, 720}};
}

std::optional<HostStream> HostStream::fromAnswer(const QByteArray& body)
{
    QJsonObject answer;
    if (!Json::parseObject(body, &answer)) {
        return std::nullopt;
    }
    return from(answer.value(QLatin1String("stream")));
}

std::optional<HostStream> HostStream::from(const QJsonValue& value)
{
    if (!value.isObject()) {
        return std::nullopt;
    }
    QJsonObject fields = value.toObject();
    HostStream stream;
    std::optional<int> width = Json::integer(fields.value(QLatin1String("width")));
    std::optional<int> height = Json::integer(fields.value(QLatin1String("height")));
    if (offered(width, height)) {
        stream.width = width;
        stream.height = height;
    }
    std::optional<int> fps = Json::integer(fields.value(QLatin1String("fps")));
    if (fps && (*fps == 30 || *fps == 60)) {
        stream.fps = fps;
    }
    std::optional<int> bitrate = Json::integer(fields.value(QLatin1String("bitrateKbps")));
    if (bitrate && *bitrate >= kMinBitrateKbps && *bitrate <= kMaxBitrateKbps) {
        stream.bitrateKbps = bitrate;
    }
    QString codec = Json::word(fields.value(QLatin1String("codec")));
    if (codec == QLatin1String(kCodecAuto) || codec == QLatin1String(kCodecHevc)
            || codec == QLatin1String(kCodecAv1) || codec == QLatin1String(kCodecH264)) {
        stream.codec = codec;
    }
    QString audio = Json::word(fields.value(QLatin1String("audio")));
    if (audio == QLatin1String(kAudioStereo) || audio == QLatin1String(kAudio51) || audio == QLatin1String(kAudio71)) {
        stream.audio = audio;
    }
    return stream;
}

bool HostStream::offered(std::optional<int> width, std::optional<int> height)
{
    if (!width || !height) {
        return false;
    }
    for (const auto& r : kResolutions) {
        if (r[0] == *width && r[1] == *height) {
            return true;
        }
    }
    return false;
}

QString HostStream::toString() const
{
    auto n = [](std::optional<int> v) { return v ? QString::number(*v) : QStringLiteral("-"); };
    return QStringLiteral("%1 %2fps %3kbps %4 audio %5")
            .arg(width ? QStringLiteral("%1x%2").arg(*width).arg(*height) : QStringLiteral("-"),
                 n(fps), n(bitrateKbps),
                 codec.isEmpty() ? QStringLiteral("-") : codec,
                 audio.isEmpty() ? QStringLiteral("-") : audio);
}

}
