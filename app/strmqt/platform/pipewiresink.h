#pragma once

#include "presentedaudiosink.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

struct pw_stream;
struct pw_thread_loop;
struct spa_hook;

namespace StrmQt {

class PipeWireRouteWatch;

// A PresentedAudioSink on PipeWire: float32 sound into a stream of its own,
// which says, every graph cycle, when the next frame it is given will be heard
// (pw_stream_get_time_n: the delay to the device, what its converter holds,
// and what is queued). The writer fills a ring; PipeWire's real-time thread
// takes from it, and pads with silence when it runs dry (an underrun).
class PipeWireSink : public PresentedAudioSink
{
public:
    // quantumFrames is the packet length, asked of the graph as its latency.
    PipeWireSink(int rate, int channels, int quantumFrames);
    ~PipeWireSink() override;

    PipeWireSink(const PipeWireSink&) = delete;
    PipeWireSink& operator=(const PipeWireSink&) = delete;

    // Connects to PipeWire; false when it is not there or refuses.
    bool open();
    // The stream failed or was disconnected: the renderer is made again.
    // Also when the graph has stopped taking from it (no output left).
    bool failed() const;

    int rate() const override { return m_Rate; }
    int channels() const override { return m_Channels; }
    int write(const float* pcm, int frames) override;
    qint64 playbackHead() override;
    bool timestamp(qint64& framePosition, qint64& heardNs) override;
    int underruns() override { return m_Underruns.load(); }
    void setMuted(bool muted) override { m_Muted = muted; }
    // The kind of device the stream is linked to (RouteOffset::routeOf), from
    // the graph: "other" until it is linked.
    QString route() override;

    // PipeWire's callbacks, on its thread.
    static void onProcessThunk(void* data);
    static void onStateChangedThunk(void* data, int old, int state, const char* error);

private:
    void process();

    int m_Rate;
    int m_Channels;
    int m_QuantumFrames;
    pw_thread_loop* m_Loop = nullptr;
    pw_stream* m_Stream = nullptr;
    spa_hook* m_Listener = nullptr;
    std::unique_ptr<PipeWireRouteWatch> m_RouteWatch;

    // A single-writer, single-reader ring: the writer's thread fills it,
    // PipeWire's takes from it.
    std::vector<float> m_Ring;
    uint64_t m_Capacity;
    std::atomic<uint64_t> m_WriteFrames{0};
    std::atomic<uint64_t> m_ReadFrames{0};
    std::atomic<int> m_Underruns{0};
    std::atomic<bool> m_Muted{false};
    std::atomic<bool> m_Failed{false};
    std::atomic<bool> m_Connected{false};
    std::atomic<bool> m_Destroying{false};
    // When PipeWire last took from it (CLOCK_MONOTONIC; 0 for never).
    std::atomic<int64_t> m_LastCycleMono{0};

    // The last reading, written by PipeWire's thread under a sequence count
    // (odd while it is being written): ring frame m_StampFrame is heard at
    // m_StampHeardMono on CLOCK_MONOTONIC.
    std::atomic<uint32_t> m_StampSeq{0};
    std::atomic<int64_t> m_StampFrame{-1};
    std::atomic<int64_t> m_StampHeardMono{0};
};

}
