#include "streampreset.h"

#include <QList>
#include <QtDebug>

namespace StrmQt {
namespace StreamPreset {

namespace {

const int kResolutions[][2] = {{3840, 2160}, {2560, 1440}, {1920, 1080}, {1280, 720}};

QList<QPair<int, int>> sizesFrom(int width, int height)
{
    QList<QPair<int, int>> sizes{{width, height}};
    for (const auto& r : kResolutions) {
        if (qint64(r[0]) * r[1] < qint64(width) * height) {
            sizes.append({r[0], r[1]});
        }
    }
    return sizes;
}

QList<int> ratesFrom(int fps)
{
    return fps > 30 ? QList<int>{fps, 30} : QList<int>{fps};
}

QStringList codecsFrom(const QString& codec)
{
    if (codec == QLatin1String(HostStream::kCodecAv1)) {
        return {HostStream::kCodecAv1, HostStream::kCodecHevc, HostStream::kCodecH264};
    }
    if (codec == QLatin1String(HostStream::kCodecHevc)) {
        return {HostStream::kCodecHevc, HostStream::kCodecH264};
    }
    if (codec == QLatin1String(HostStream::kCodecH264)) {
        return {HostStream::kCodecH264};
    }
    // Moonlight Qt's own choice, which already prefers the best codec the
    // GPU decodes.
    return {HostStream::kCodecAuto};
}

}

QString Settings::toString() const
{
    auto n = [](std::optional<int> v) { return v ? QString::number(*v) : QStringLiteral("-"); };
    return QStringLiteral("%1x%2 %3fps %4kbps codec %5 audio %6 hdr %7 pacing %8")
            .arg(n(width), n(height), n(fps), n(bitrateKbps),
                 codec.isEmpty() ? QStringLiteral("-") : codec,
                 audio.isEmpty() ? QStringLiteral("-") : audio)
            .arg(hdr ? "on" : "off", framePacing ? "on" : "off");
}

int automaticBitrate(int height, int fps)
{
    int kbps = height >= 2160 ? 40000 : height >= 1440 ? 25000 : height >= 1080 ? 15000 : 8000;
    return fps > 30 ? kbps * 3 / 2 : kbps;
}

Settings prefsFor(const HostStream& stream, const HostStream& current, const Decoders& decoders)
{
    int wantWidth = stream.width ? *stream.width : current.width ? *current.width : 1920;
    int wantHeight = stream.height ? *stream.height : current.height ? *current.height : 1080;
    int wantFps = stream.fps ? *stream.fps : current.fps && *current.fps > 0 ? *current.fps : 30;
    QString wantCodec = stream.codec.isEmpty() ? QString::fromLatin1(HostStream::kCodecAuto) : stream.codec;

    bool found = false;
    int width = wantWidth;
    int height = wantHeight;
    int fps = wantFps;
    QString codec = wantCodec;
    for (const auto& size : sizesFrom(wantWidth, wantHeight)) {
        for (int rate : ratesFrom(wantFps)) {
            for (const QString& c : codecsFrom(wantCodec)) {
                if (decoders && decoders(c, size.first, size.second, rate)) {
                    width = size.first;
                    height = size.second;
                    fps = rate;
                    codec = c;
                    found = true;
                    break;
                }
            }
            if (found) break;
        }
        if (found) break;
    }
    if (!found) {
        width = wantHeight > 1080 ? 1920 : wantWidth;
        height = wantHeight > 1080 ? 1080 : wantHeight;
        fps = wantFps;
        codec = QString::fromLatin1(HostStream::kCodecAuto);
        qWarning() << "StrmQt stream: nothing decodes" << wantCodec << "at any size; streaming" << width << "x"
                   << height << "and letting Moonlight pick the codec";
    }

    bool smaller = width != wantWidth || height != wantHeight;
    bool slower = fps != wantFps;
    // Automatic resolving to a codec is not a step down.
    bool otherCodec = codec != wantCodec
            && !(wantCodec == QLatin1String(HostStream::kCodecAuto) && codec != QLatin1String(HostStream::kCodecAuto));
    if (smaller || slower || otherCodec) {
        qInfo() << "StrmQt stream: this computer cannot decode" << wantCodec << "at" << wantWidth << "x" << wantHeight
                << wantFps << "fps; streaming" << codec << "at" << width << "x" << height << fps << "fps";
    }

    Settings settings;
    if (stream.width || smaller) {
        settings.width = width;
        settings.height = height;
    }
    if (stream.fps || slower) {
        settings.fps = fps;
    }
    std::optional<int> bitrate = stream.bitrateKbps ? stream.bitrateKbps : current.bitrateKbps;
    if (smaller || slower) {
        int cap = automaticBitrate(height, fps);
        bitrate = bitrate ? qMin(*bitrate, cap) : cap;
    }
    if (bitrate && (stream.bitrateKbps || smaller || slower)) {
        settings.bitrateKbps = bitrate;
    }
    if (!stream.codec.isEmpty() || otherCodec) {
        settings.codec = codec;
    }
    settings.audio = stream.audio;
    return settings;
}

}
}
