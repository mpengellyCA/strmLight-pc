#include "rebuildatd.h"

namespace StrmQt {

void RebuildAtD::rebuilt(bool atD, qint64 nowNs)
{
    m_Pending = atD;
    m_SinceNs = nowNs;
}

bool RebuildAtD::waits(bool canSchedule, bool haveTime, qint64 nowNs)
{
    if (!m_Pending) {
        return false;
    }
    if (!canSchedule || nowNs - m_SinceNs > kMaxWaitNs) {
        m_Pending = false;
        return false;
    }
    return !haveTime;
}

}
