#include "planfloor.h"

namespace StrmQt {

qint64 PlanFloor::asSoon(bool wantScheduled, qint64 measuredNs)
{
    m_AtD = false;
    if (wantScheduled || m_FloorNs < 0) {
        m_FloorNs = measuredNs;
    }
    return m_FloorNs;
}

qint64 PlanFloor::atD(qint64 nowNs, const std::function<qint64(qint64)>& scheduledEstimateNs, bool changed)
{
    if (!m_AtD) {
        m_AtD = true;
        m_RefreshedAt = nowNs;
        if (!changed) {
            return m_FloorNs;
        }
    }
    if (changed || nowNs - m_RefreshedAt >= kRefreshNs) {
        m_RefreshedAt = nowNs;
        qint64 estimate = scheduledEstimateNs(nowNs);
        if (estimate >= 0) {
            m_FloorNs = estimate;
        }
    }
    return m_FloorNs;
}

}
