#pragma once

#include "hoststream.h"

#include <functional>
#include <optional>

namespace StrmQt {

// Turns the stream StrmQt sends into Moonlight Qt's own settings, stepped
// down to what this computer decodes. A port of StreamPreset.prefsFor in
// StrmLight for Android; the difference on a PC is "auto", which is left to
// Moonlight Qt (it picks the best codec the GPU decodes) rather than named.
namespace StreamPreset {

// What the computer can decode. `codec` is one of HostStream's kCodec
// constants (kCodecAuto included).
using Decoders = std::function<bool(const QString& codec, int width, int height, int fps)>;

// What to write into Moonlight's settings. Unset fields stay as they are.
struct Settings
{
    std::optional<int> width;
    std::optional<int> height;
    std::optional<int> fps;
    std::optional<int> bitrateKbps;
    // One of HostStream's kCodec constants; empty leaves it.
    QString codec;
    // One of HostStream's kAudio constants; empty leaves it.
    QString audio;
    // Always off: KWin's virtual screen on the host cannot be HDR.
    bool hdr = false;
    // Always on: paced for smooth video.
    bool framePacing = true;

    QString toString() const;
};

// Each setting StrmQt sends is written; one it leaves out (or sent as
// nonsense) stays as Moonlight has it, in `current` (only size, rate and
// bitrate are read).
//
// When the computer cannot decode the codec at that size and rate, the next
// codec is tried (AV1, then HEVC, then H.264), then 30 fps instead of 60,
// then the next smaller resolution (4K, 1440p, 1080p, 720p). A stream made
// smaller or slower has its bitrate capped at what StrmQt would choose by
// itself for it. When nothing decodes at all, the query cannot be trusted:
// at most 1080p, and Moonlight picks the codec.
Settings prefsFor(const HostStream& stream, const HostStream& current, const Decoders& decoders);

// As StrmQt's automaticBitrate: what it chooses for a size and rate by itself.
int automaticBitrate(int height, int fps);

}

}
