#pragma once

#include <QtGlobal>

#include <functional>

namespace StrmQt {

// This player's floor in its GlidePlan: the least delay (host capture to
// heard) it can play at.
//
// Playing as soon as it can, it is that delay as measured, taken while the
// player is about to go to D, so going there starts where it is (playing
// alone, once is enough). Its first packet at D decides on it whether the
// player is a joiner.
//
// Playing at D, the output holds only the host's aheadMs, not the full
// buffer and queue it held as soon as it could: the floor is then the
// scheduled estimate (the report's asSoonMs: typical lateness, lead, offset
// and slack), the same measurement the host's line comes from, taken a second
// after it got to D and once a second from then on, and at once when the
// route or its offset changes.
class PlanFloor
{
public:
    static constexpr qint64 kRefreshNs = 1'000'000'000LL;

    // The floor now; negative while there is none.
    qint64 floorNs() const { return m_FloorNs; }

    // Playing as soon as it can: measuredNs is that delay, negative until it
    // is believed.
    qint64 asSoon(bool wantScheduled, qint64 measuredNs);

    // Playing at D: asks scheduledEstimateNs (given the time; negative when
    // there is none, which keeps the floor) at most once a second, and at
    // once when `changed` (a new route or offset).
    qint64 atD(qint64 nowNs, const std::function<qint64(qint64)>& scheduledEstimateNs, bool changed);

private:
    qint64 m_FloorNs = -1;
    bool m_AtD = false;
    qint64 m_RefreshedAt = 0;
};

}
