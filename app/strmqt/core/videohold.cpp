#include "videohold.h"

#include "glideplan.h"
#include "playtogether.h"

#include <cmath>

namespace StrmQt {

VideoHold::VideoHold(PlayTogether* together, HostClockFn hostClock)
    : m_Together(together), m_HostClock(std::move(hostClock)), m_Schedule(30, kMinFrames)
{
}

void VideoHold::stop()
{
    {
        std::lock_guard<std::mutex> lock(m_Lock);
        m_Stopped = true;
    }
    m_Together->setPictureAv(std::nan(""), std::nan(""));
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

std::optional<qint64> VideoHold::dueNs(qint64 rtpNs, qint64 nowNs)
{
    std::optional<ClockEstimate::Result> clock = m_HostClock();
    std::optional<qint64> base = m_Schedule.baseNs(nowNs);
    if (!clock || !base) {
        return std::nullopt;
    }
    std::lock_guard<std::mutex> lock(m_Lock);
    if (rtpNs <= m_ReleasedThroughRtpNs) {
        // Let go by a switch to instant: shown as it comes.
        return std::nullopt;
    }
    for (const auto& [rtp, due] : m_Dues) {
        if (rtp == rtpNs) {
            return due;
        }
    }
    const qint64 captured = *base + rtpNs;
    qint64 delay;
    if (captured < m_LastSteppedNs) {
        // An older frame asked for again (gone from the memo): the delay as
        // it stands. Stepped, it would count the gap back to the newest frame
        // again on the next one.
        delay = m_Glide.appliedNs();
    }
    else {
        m_LastSteppedNs = captured;
        // The host's instant/synced switches, the pair read once (none: today's glide).
        const std::optional<ModeSwitch::Pair> modes = m_Together->pictureModes();
        const PictureGlide::Step step = PictureGlide::step(modes, captured, m_ShownInstant);
        m_ShownInstant = PictureGlide::shownInstant(modes, step);
        if (step == PictureGlide::Step::Instant) {
            m_Glide.set(0);
            m_LastTargetNs = 0;
            delay = 0;
        }
        else {
            const std::shared_ptr<const GlidePlan> plan = m_Together->plan();
            const qint64 target = GlidePlan::pictureTargetNs(plan.get(), captured, m_Together->target(),
                                                             m_Together->ownSoundNs(), m_Together->lipSyncNs());
            m_LastTargetNs = target;
            if (step == PictureGlide::Step::Jump && PictureGlide::canJump(plan.get(), m_Together->soundPassing())) {
                // Onto D at once, as the sound. A sound that cannot jump (no
                // plan, untimed, passing through): the picture glides.
                m_Glide.set(PictureGlide::jumpTargetNs(plan.get(), captured, target));
            }
            delay = m_Glide.delayNs(target, captured, PictureGlide::rateFor(m_Together->tunables().glideRatePct));
        }
    }
    std::optional<qint64> due = delay > 0 ? std::optional<qint64>(clock->localAt(captured + delay)) : std::nullopt;
    m_Dues.emplace_back(rtpNs, due);
    if (m_Dues.size() > kDuesKept) {
        m_Dues.pop_front();
    }
    return due;
}

bool VideoHold::releaseQueued(qint64 headRtpNs, qint64 newestRtpNs, qint64 nowNs)
{
    const std::optional<ModeSwitch::Pair> modes = m_Together->pictureModes();
    const std::optional<qint64> base = modes ? m_Schedule.baseNs(nowNs) : std::nullopt;
    if (!base || !PictureGlide::releaseQueued(modes, *base + headRtpNs, *base + newestRtpNs)) {
        return false;
    }
    std::lock_guard<std::mutex> lock(m_Lock);
    m_ReleasedThroughRtpNs = std::max(m_ReleasedThroughRtpNs, newestRtpNs);
    return true;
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
    qint64 applied;
    qint64 target;
    {
        std::lock_guard<std::mutex> lock(m_Lock);
        if (m_Stopped || nowNs - m_ReportedAt < 1'000'000'000LL) {
            return;
        }
        m_ReportedAt = nowNs;
        applied = m_Glide.appliedNs();
        target = m_LastTargetNs;
    }
    m_Together->setPictureAv(double(applied) / 1e6, double(target) / 1e6);
    if (m_Schedule.baseNs(nowNs) && m_Schedule.pastStart(nowNs)) {
        // Typical, not the latest: a picture that misses its time is shown a
        // little late. For the status only: the picture does not set D.
        m_Together->setVideoLatencyMs(double(m_Schedule.typicalLateNs(nowNs) + kDecodeNs) / 1e6);
    }
}

}
