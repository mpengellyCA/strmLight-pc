#include "pipewiresink.h"

#include "monotonic.h"
#include "pipewireroute.h"
#include "presentedtime.h"

#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>

#include <QDebug>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <ctime>
#include <mutex>
#include <thread>

namespace StrmQt {

namespace {

// How long write() waits for room before it gives up on a stalled stream.
constexpr auto kWriteWait = std::chrono::milliseconds(100);
// The ring: a second, far more than the writer keeps ahead (aheadMs).
constexpr int kRingSeconds = 1;

qint64 monotonicNs()
{
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return qint64(ts.tv_sec) * 1'000'000'000LL + ts.tv_nsec;
}

const pw_stream_events& streamEvents()
{
    static const pw_stream_events events = [] {
        pw_stream_events e;
        std::memset(&e, 0, sizeof(e));
        e.version = PW_VERSION_STREAM_EVENTS;
        e.state_changed = [](void* data, pw_stream_state old, pw_stream_state state, const char* error) {
            PipeWireSink::onStateChangedThunk(data, int(old), int(state), error);
        };
        e.process = [](void* data) { PipeWireSink::onProcessThunk(data); };
        return e;
    }();
    return events;
}

}

PipeWireSink::PipeWireSink(int rate, int channels, int quantumFrames)
    : m_Rate(rate),
      m_Channels(channels),
      m_QuantumFrames(quantumFrames),
      m_Capacity(uint64_t(rate) * kRingSeconds)
{
    m_Ring.assign(static_cast<size_t>(m_Capacity * uint64_t(channels)), 0.0f);
}

PipeWireSink::~PipeWireSink()
{
    m_Destroying = true;
    if (m_Loop) {
        pw_thread_loop_stop(m_Loop);
    }
    m_RouteWatch.reset();
    if (m_Stream) {
        pw_stream_destroy(m_Stream);
    }
    if (m_Loop) {
        pw_thread_loop_destroy(m_Loop);
    }
    delete m_Listener;
}

void PipeWireSink::onProcessThunk(void* data)
{
    static_cast<PipeWireSink*>(data)->process();
}

void PipeWireSink::onStateChangedThunk(void* data, int, int state, const char* error)
{
    auto* self = static_cast<PipeWireSink*>(data);
    switch (pw_stream_state(state)) {
    case PW_STREAM_STATE_STREAMING:
    case PW_STREAM_STATE_PAUSED:
        self->m_Connected = true;
        if (self->m_RouteWatch) {
            self->m_RouteWatch->update(); // its node id is known now
        }
        break;
    case PW_STREAM_STATE_ERROR:
        qWarning() << "StrmQt audio: PipeWire stream error:" << (error ? error : "");
        self->m_Failed = true;
        break;
    case PW_STREAM_STATE_UNCONNECTED:
        if (self->m_Connected && !self->m_Destroying) {
            qWarning() << "StrmQt audio: the PipeWire stream was disconnected";
            self->m_Failed = true;
        }
        break;
    default:
        break;
    }
}

bool PipeWireSink::open()
{
    static std::once_flag initialised;
    std::call_once(initialised, []() { pw_init(nullptr, nullptr); });

    m_Loop = pw_thread_loop_new("StrmLight audio", nullptr);
    if (!m_Loop) {
        return false;
    }
    pw_properties* props = pw_properties_new(PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Playback",
                                             PW_KEY_MEDIA_ROLE, "Game", PW_KEY_APP_NAME, "StrmLight",
                                             PW_KEY_NODE_NAME, "StrmLight", nullptr);
    pw_properties_setf(props, PW_KEY_NODE_LATENCY, "%d/%d", m_QuantumFrames, m_Rate);

    pw_thread_loop_lock(m_Loop);
    m_Listener = new spa_hook();
    m_Stream = pw_stream_new_simple(pw_thread_loop_get_loop(m_Loop), "StrmLight", props, &streamEvents(), this);
    if (!m_Stream) {
        pw_thread_loop_unlock(m_Loop);
        return false;
    }
    spa_audio_info_raw info;
    std::memset(&info, 0, sizeof(info));
    info.format = SPA_AUDIO_FORMAT_F32;
    info.rate = uint32_t(m_Rate);
    info.channels = uint32_t(m_Channels);
    // Moonlight's order: FL, FR, C, LFE, then the surrounds.
    static const uint32_t positions[8] = {SPA_AUDIO_CHANNEL_FL, SPA_AUDIO_CHANNEL_FR, SPA_AUDIO_CHANNEL_FC,
                                          SPA_AUDIO_CHANNEL_LFE, SPA_AUDIO_CHANNEL_RL, SPA_AUDIO_CHANNEL_RR,
                                          SPA_AUDIO_CHANNEL_SL, SPA_AUDIO_CHANNEL_SR};
    if (m_Channels == 6) {
        static const uint32_t five[6] = {SPA_AUDIO_CHANNEL_FL, SPA_AUDIO_CHANNEL_FR, SPA_AUDIO_CHANNEL_FC,
                                         SPA_AUDIO_CHANNEL_LFE, SPA_AUDIO_CHANNEL_SL, SPA_AUDIO_CHANNEL_SR};
        std::copy(five, five + 6, info.position);
    }
    else {
        std::copy(positions, positions + std::min(m_Channels, 8), info.position);
    }
    uint8_t buffer[1024];
    spa_pod_builder builder = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
    const spa_pod* params[1] = {spa_format_audio_raw_build(&builder, SPA_PARAM_EnumFormat, &info)};
    int res = pw_stream_connect(m_Stream, PW_DIRECTION_OUTPUT, PW_ID_ANY,
                                pw_stream_flags(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS
                                                | PW_STREAM_FLAG_RT_PROCESS),
                                params, 1);
    // pw_stream_new_simple's core exists once the stream is connected.
    if (res >= 0 && pw_stream_get_core(m_Stream)) {
        m_RouteWatch = std::make_unique<PipeWireRouteWatch>(pw_stream_get_core(m_Stream), m_Stream);
    }
    pw_thread_loop_unlock(m_Loop);
    if (res < 0) {
        qWarning() << "StrmQt audio: PipeWire refused the stream:" << res;
        return false;
    }
    if (pw_thread_loop_start(m_Loop) < 0) {
        return false;
    }
    return true;
}

bool PipeWireSink::failed() const
{
    return m_Failed.load() || PresentedTime::stalled(m_LastCycleMono.load(), monotonicNs());
}

void PipeWireSink::process()
{
    m_LastCycleMono.store(monotonicNs());
    pw_buffer* b = pw_stream_dequeue_buffer(m_Stream);
    if (!b) {
        return;
    }
    spa_buffer* buf = b->buffer;
    auto* dst = static_cast<float*>(buf->datas[0].data);
    if (!dst) {
        pw_stream_queue_buffer(m_Stream, b);
        return;
    }
    uint32_t stride = uint32_t(sizeof(float)) * uint32_t(m_Channels);
    uint64_t n = buf->datas[0].maxsize / stride;
    if (b->requested != 0) {
        n = std::min<uint64_t>(n, b->requested);
    }
    uint64_t written = m_WriteFrames.load(std::memory_order_acquire);
    uint64_t read = m_ReadFrames.load(std::memory_order_relaxed);
    uint64_t take = std::min<uint64_t>(written - read, n);
    bool muted = m_Muted.load();
    for (uint64_t i = 0; i < take; i++) {
        const float* from = m_Ring.data() + ((read + i) % m_Capacity) * uint64_t(m_Channels);
        float* to = dst + i * uint64_t(m_Channels);
        if (muted) {
            std::memset(to, 0, stride);
        }
        else {
            std::memcpy(to, from, stride);
        }
    }
    if (take < n) {
        std::memset(dst + take * uint64_t(m_Channels), 0, size_t((n - take) * stride));
        if (read > 0 || take > 0) {
            // Ran dry once it had begun: what comes next is heard that much later.
            m_Underruns.fetch_add(1);
        }
    }
    m_ReadFrames.store(read + take, std::memory_order_release);
    buf->datas[0].chunk->offset = 0;
    buf->datas[0].chunk->stride = int32_t(stride);
    buf->datas[0].chunk->size = uint32_t(n * stride);
    b->size = n; // frames: pw_time.queued counts them
    pw_stream_queue_buffer(m_Stream, b);

    pw_time time;
    if (pw_stream_get_time_n(m_Stream, &time, sizeof(time)) == 0 && time.rate.denom != 0) {
        qint64 heard = time.now + PresentedTime::pipeWireAheadNs(time.delay, time.rate.num, time.rate.denom,
                                                                 time.buffered, time.queued, m_Rate);
        m_StampSeq.fetch_add(1, std::memory_order_acq_rel);
        m_StampFrame.store(int64_t(read + take), std::memory_order_relaxed);
        m_StampHeardMono.store(heard, std::memory_order_relaxed);
        m_StampSeq.fetch_add(1, std::memory_order_acq_rel);
    }
}

int PipeWireSink::write(const float* pcm, int frames)
{
    auto giveUpAt = std::chrono::steady_clock::now() + kWriteWait;
    int done = 0;
    while (done < frames && !m_Failed.load()) {
        uint64_t written = m_WriteFrames.load(std::memory_order_relaxed);
        uint64_t read = m_ReadFrames.load(std::memory_order_acquire);
        uint64_t room = m_Capacity - (written - read);
        if (room == 0) {
            if (std::chrono::steady_clock::now() >= giveUpAt) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            continue;
        }
        uint64_t n = std::min<uint64_t>(room, uint64_t(frames - done));
        for (uint64_t i = 0; i < n; i++) {
            std::memcpy(m_Ring.data() + ((written + i) % m_Capacity) * uint64_t(m_Channels),
                        pcm + (uint64_t(done) + i) * uint64_t(m_Channels), sizeof(float) * size_t(m_Channels));
        }
        m_WriteFrames.store(written + n, std::memory_order_release);
        done += int(n);
    }
    return done;
}

qint64 PipeWireSink::playbackHead()
{
    return qint64(m_ReadFrames.load(std::memory_order_acquire));
}

bool PipeWireSink::timestamp(qint64& framePosition, qint64& heardNs)
{
    for (int tries = 0; tries < 4; tries++) {
        uint32_t before = m_StampSeq.load(std::memory_order_acquire);
        if (before & 1) {
            continue;
        }
        int64_t frame = m_StampFrame.load(std::memory_order_relaxed);
        int64_t heardMono = m_StampHeardMono.load(std::memory_order_relaxed);
        if (m_StampSeq.load(std::memory_order_acquire) != before) {
            continue;
        }
        if (frame < 0) {
            return false;
        }
        framePosition = frame;
        heardNs = PresentedTime::onThisClock(heardMono, monotonicNs(), nowNs());
        return true;
    }
    return false;
}

QString PipeWireSink::route()
{
    // PipeWire's delay already includes the device's own (Bluetooth's codec
    // delay too); the route picks the host's offset for this kind of device.
    return m_RouteWatch ? m_RouteWatch->route() : QStringLiteral("other");
}

}
