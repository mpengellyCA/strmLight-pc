#pragma once

#include <QString>
#include <QtGlobal>

namespace StrmQt {

// Where the audio writer's sound goes: one output stream of float32
// interleaved PCM that can say when a frame it was given is heard, which is
// what playing together needs from an audio API. Linux: PipeWire
// (pw_stream_get_time_n); Windows: WASAPI; the browser: an AudioWorklet.
// Called on the writer's thread only.
class PresentedAudioSink
{
public:
    virtual ~PresentedAudioSink() = default;

    virtual int rate() const = 0;
    virtual int channels() const = 0;
    // Writes up to `frames` frames, waiting (briefly, never for good) while
    // the stream is full; how many it took.
    virtual int write(const float* pcm, int frames) = 0;
    // How many of the frames written the device has taken so far (0 before
    // it starts).
    virtual qint64 playbackHead() = 0;
    // Frame `framePosition` (counted from the first written) is heard at
    // local time `heardNs` (nowNs()); false while the stream cannot say yet.
    virtual bool timestamp(qint64& framePosition, qint64& heardNs) = 0;
    // How often the stream ran dry.
    virtual int underruns() = 0;
    // Silent (true) or heard; nothing written is lost either way.
    virtual void setMuted(bool muted) = 0;
    // The output it plays on, as RouteOffset::routeOf names it.
    virtual QString route() = 0;
};

}
