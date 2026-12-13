#include "pictureglide.h"

#include "modeplayhead.h"

#include "synctunables.h"

#include <algorithm>
#include <cmath>

namespace StrmQt {

double PictureGlide::rateFor(double glideRatePct)
{
    double pct = glideRatePct > 0.0 ? std::min(glideRatePct, SyncTunables::kMaxGlideRatePct)
                                    : SyncTunables::kMaxGlideRatePct;
    return pct / 100.0 * kRateMargin;
}

qint64 PictureGlide::delayNs(qint64 targetNs, qint64 capturedNs, double rate)
{
    qint64 target = std::max<qint64>(0, targetNs);
    qint64 step = m_Started ? std::max<qint64>(0, std::min(capturedNs - m_LastCapturedNs, kMaxStepNs)) : 0;
    m_Started = true;
    m_LastCapturedNs = capturedNs;
    // Java's Math.round: half up.
    qint64 most = qint64(std::floor(double(step) * rate + 0.5));
    if (target > m_AppliedNs) {
        m_AppliedNs = std::min(target, m_AppliedNs + most);
    }
    else {
        m_AppliedNs = std::max(target, m_AppliedNs - most);
    }
    return m_AppliedNs;
}

void PictureGlide::set(qint64 appliedNs)
{
    m_AppliedNs = std::max<qint64>(0, appliedNs);
    m_Started = false;
}

PictureGlide::Step PictureGlide::step(const std::optional<ModeSwitch::Pair>& modes, qint64 capturedNs,
                                      bool shownInstant)
{
    if (!modes) {
        return Step::Glide;
    }
    if (ModeSwitch::instantAt(modes, capturedNs)) {
        return Step::Instant;
    }
    return shownInstant && ModePlayhead::jumpAt(modes, capturedNs) ? Step::Jump : Step::Glide;
}

bool PictureGlide::shownInstant(const std::optional<ModeSwitch::Pair>& modes, Step step)
{
    return modes && step == Step::Instant;
}

bool PictureGlide::canJump(const GlidePlan* plan, bool soundPassing)
{
    return plan && plan->asSoonNs >= 0 && !soundPassing;
}

qint64 PictureGlide::jumpTargetNs(const GlidePlan* plan, qint64 capturedNs, qint64 targetNs)
{
    if (!plan) {
        return targetNs;
    }
    return plan->scheduled ? plan->delayNs(capturedNs)
                           : GlidePlan::delayNsFor(plan->prev, plan->move, capturedNs, plan->asSoonNs);
}

bool PictureGlide::releaseQueued(const std::optional<ModeSwitch::Pair>& modes, qint64 headCapturedNs,
                                 qint64 newestCapturedNs)
{
    return modes && !ModeSwitch::instantAt(modes, headCapturedNs) && ModeSwitch::instantAt(modes, newestCapturedNs);
}

}
