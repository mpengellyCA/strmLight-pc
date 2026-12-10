#pragma once

#include <QtGlobal>

#include <cstdint>

namespace StrmQt {

// The arithmetic of when sound is heard, kept apart from the audio APIs so it
// can be tested without them.
namespace PresentedTime {

// A reading of another monotonic clock (otherNs), moved to this one: both
// clocks read now as otherNowNs and nowNs. Each is read afresh for every
// conversion, so a difference in their rates (CLOCK_MONOTONIC is slewed by
// NTP, CLOCK_MONOTONIC_RAW is not) never builds up.
inline qint64 onThisClock(qint64 otherNs, qint64 otherNowNs, qint64 nowNs)
{
    return nowNs - (otherNowNs - otherNs);
}

// From a PipeWire stream's time (pw_stream_get_time_n), read just after a
// buffer was queued: how long after the reading's `now` the next frame
// queued will be heard. delay is in the graph's ticks (rateNum/rateDenom
// seconds each), up to the device; buffered is frames held in the stream's
// converter; queued is frames in buffers queued and not yet taken (the
// stream's pw_buffer.size counts frames).
inline qint64 pipeWireAheadNs(int64_t delay, int32_t rateNum, uint32_t rateDenom, uint64_t buffered,
                              uint64_t queued, int streamRate)
{
    qint64 graph = rateDenom != 0 ? qint64(delay) * rateNum * 1'000'000'000LL / qint64(rateDenom) : 0;
    qint64 stream = streamRate > 0 ? qint64(buffered + queued) * 1'000'000'000LL / streamRate : 0;
    return graph + stream;
}

// A stream that cycled (lastCycleNs, 0 for never) and has not for more than
// limitNs has stalled: its output is gone.
inline bool stalled(qint64 lastCycleNs, qint64 nowNs, qint64 limitNs = 500'000'000LL)
{
    return lastCycleNs != 0 && nowNs - lastCycleNs > limitNs;
}

}

}
