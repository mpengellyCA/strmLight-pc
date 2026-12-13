#include "pictureglide.h"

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

}
