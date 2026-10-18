#pragma once

#include <QByteArray>
#include <QJsonValue>
#include <QString>

#include <optional>

namespace StrmQt {

// The stream's picture and sound as StrmQt sets them (Settings › StrmLight ›
// Picture and sound), from the "stream" object of GET /api/strmlight/host:
// {"width":3840,"height":2160,"fps":30,"bitrateKbps":40000,"codec":"auto","audio":"2"}.
//
// Read tolerantly: unknown fields are ignored, and a field that is missing
// or makes no sense is unset, so the setting it would have made stays as it
// is. A resolution counts only as one of the four StrmQt offers.
struct HostStream
{
    static constexpr const char* kCodecAuto = "auto";
    static constexpr const char* kCodecHevc = "hevc";
    static constexpr const char* kCodecAv1 = "av1";
    static constexpr const char* kCodecH264 = "h264";

    static constexpr const char* kAudioStereo = "2";
    static constexpr const char* kAudio51 = "51";
    static constexpr const char* kAudio71 = "71";

    static constexpr int kMinBitrateKbps = 1000;
    static constexpr int kMaxBitrateKbps = 150000;

    // Both set or both unset.
    std::optional<int> width;
    std::optional<int> height;
    // 30 or 60.
    std::optional<int> fps;
    std::optional<int> bitrateKbps;
    // One of the kCodec constants; empty when not set.
    QString codec;
    // One of the kAudio constants; empty when not set.
    QString audio;

    // The "stream" of a StrmQt answer; nothing when there is none (a StrmQt
    // from before StrmQt set the stream), or the answer is not JSON.
    static std::optional<HostStream> fromAnswer(const QByteArray& body);

    // `stream` is the "stream" member; anything but an object gives nothing.
    static std::optional<HostStream> from(const QJsonValue& stream);

    // Whether width x height is one of the resolutions StrmQt offers.
    static bool offered(std::optional<int> width, std::optional<int> height);

    QString toString() const;
};

}
