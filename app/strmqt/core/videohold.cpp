#include "videohold.h"

#include "glideplan.h"
#include "playtogether.h"

namespace StrmQt {

VideoHold::VideoHold(PlayTogether* together, HostClockFn hostClock)
    : m_Together(together), m_HostClock(std::move(hostClock)), m_Schedule(30, kMinFrames)
{
}

qint64 VideoHold::arrived(uint32_t rtp90k, int frameNumber, qint64 receivedNs)
{
    qint64 rtpNs;
    bool count;
    {
        std::lock_guard<std::mutex> lock(m_Lock);
        qint64 rtp = qint64(rtp90k);
        if (m_LastRtp >= 0 && rtp < m_LastRtp && m_LastRtp - rtp > (1LL << 31)) {
            m_Wraps++;
        }
        m_LastRtp = rtp;
        qint64 unwrapped = rtp + (m_Wraps << 32);
        m_LastUnwrapped = unwrapped;
        rtpNs = MediaSchedule::videoNs(unwrapped);
        count = frameNumber != m_LastFrameNumber && receivedNs != 0;
        if (count) {
            m_LastFrameNumber = frameNumber;
        }
    }
    if (count) {
        std::optional<ClockEstimate::Result> clock = m_HostClock();
        if (clock) {
            m_Schedule.arrived(rtpNs, clock->at(receivedNs), receivedNs);
        }
    }
    return rtpNs;
}

qint64 VideoHold::rtpNsNear(uint32_t rtp90k) const
{
    qint64 last = m_LastUnwrapped.load();
    // The unwrapped value with these low 32 bits closest to the last arrival.
    qint64 candidate = (last & ~0xFFFFFFFFLL) | qint64(rtp90k);
    if (candidate - last > (1LL << 31)) {
        candidate -= 1LL << 32;
    }
    else if (last - candidate > (1LL << 31)) {
        candidate += 1LL << 32;
    }
    return MediaSchedule::videoNs(candidate);
}

std::optional<qint64> VideoHold::dueNs(qint64 rtpNs, qint64 nowNs) const
{
    std::shared_ptr<const GlidePlan> plan = m_Together->plan();
    if (!plan || !plan->scheduled) {
        return std::nullopt;
    }
    std::optional<ClockEstimate::Result> clock = m_HostClock();
    std::optional<qint64> base = m_Schedule.baseNs(nowNs);
    if (!clock || !base) {
        return std::nullopt;
    }
    qint64 captured = *base + rtpNs;
    if (plan->move.toMs() == 0 && !GlidePlan::underPrev(plan->prev, plan->move, captured) && plan->atFloor(captured)) {
        // Down the line to the sound's floor: as soon as it can, as the sound.
        return std::nullopt;
    }
    // The same floored line as the sound.
    return clock->localAt(captured + plan->delayNs(captured));
}

bool VideoHold::waitsForBase(qint64 nowNs) const
{
    std::shared_ptr<const GlidePlan> plan = m_Together->plan();
    if (!plan || !plan->scheduled || plan->move.toMs() == 0) {
        return false; // the sound plays as soon as it can: so does the picture
    }
    return m_HostClock() && !m_Schedule.baseNs(nowNs);
}

void VideoHold::report(qint64 nowNs)
{
    {
        std::lock_guard<std::mutex> lock(m_Lock);
        if (nowNs - m_ReportedAt < 1'000'000'000LL) {
            return;
        }
        m_ReportedAt = nowNs;
    }
    if (m_Schedule.baseNs(nowNs) && m_Schedule.pastStart(nowNs)) {
        // Typical, not the latest: a picture that misses its time is shown a
        // little late. For the status only: the picture does not set D.
        m_Together->setVideoLatencyMs(double(m_Schedule.typicalLateNs(nowNs) + kDecodeNs) / 1e6);
    }
}

}
