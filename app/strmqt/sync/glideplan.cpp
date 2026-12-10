#include "glideplan.h"

#include <algorithm>
#include <cmath>

namespace StrmQt {

namespace {

// Java's Math.round: half rounds up, toward positive infinity.
qint64 roundHalfUp(double x)
{
    return qint64(std::floor(x + 0.5));
}

const DelayMove& inForce(const std::optional<DelayMove>& prev, const DelayMove& move, qint64 packetHostNs)
{
    return GlidePlan::underPrev(prev, move, packetHostNs) ? *prev : move;
}

}

GlidePlan::GlidePlan(std::optional<DelayMove> prev, const DelayMove& move, qint64 asSoonNs, bool scheduled)
    : prev(std::move(prev)), move(move), asSoonNs(asSoonNs), scheduled(scheduled)
{
}

qint64 GlidePlan::delayNs(qint64 packetHostNs) const
{
    return delayNsFor(prev, move, packetHostNs, asSoonNs);
}

double GlidePlan::speed(qint64 packetHostNs) const
{
    return speedFor(prev, move, packetHostNs, asSoonNs);
}

bool GlidePlan::atFloor(qint64 packetHostNs) const
{
    return atFloor(prev, move, packetHostNs, asSoonNs);
}

bool GlidePlan::underPrev(const std::optional<DelayMove>& prev, const DelayMove& move, qint64 packetHostNs)
{
    return prev.has_value() && packetHostNs < move.atHostNs();
}

qint64 GlidePlan::lineNs(const std::optional<DelayMove>& prev, const DelayMove& move, qint64 packetHostNs)
{
    return roundHalfUp(inForce(prev, move, packetHostNs).delayAtMs(packetHostNs) * 1'000'000.0);
}

qint64 GlidePlan::delayNsFor(const std::optional<DelayMove>& prev, const DelayMove& move, qint64 packetHostNs,
                             qint64 asSoonNs)
{
    qint64 line = lineNs(prev, move, packetHostNs);
    return asSoonNs >= 0 ? std::max(line, asSoonNs) : line;
}

bool GlidePlan::atFloor(const std::optional<DelayMove>& prev, const DelayMove& move, qint64 packetHostNs,
                        qint64 asSoonNs)
{
    return asSoonNs >= 0 && lineNs(prev, move, packetHostNs) <= asSoonNs;
}

double GlidePlan::speedFor(const std::optional<DelayMove>& prev, const DelayMove& move, qint64 packetHostNs,
                           qint64 asSoonNs)
{
    if (atFloor(prev, move, packetHostNs, asSoonNs)) {
        return 1.0;
    }
    return speedFor(inForce(prev, move, packetHostNs), packetHostNs);
}

double GlidePlan::speedFor(const DelayMove& move, qint64 packetHostNs)
{
    return move.speedAt(packetHostNs);
}

bool GlidePlan::lineAtFloor(const std::optional<DelayMove>& prev, const DelayMove& move, qint64 packetHostNs,
                            qint64 asSoonNs, qint64 jumpNs)
{
    return lineNs(prev, move, packetHostNs) >= asSoonNs - jumpNs;
}

bool GlidePlan::isJoiner(const std::optional<DelayMove>& prev, const DelayMove& move, qint64 packetHostNs,
                         qint64 asSoonNs, qint64 jumpNs)
{
    qint64 line = lineNs(prev, move, packetHostNs);
    if (line > std::max<qint64>(0, asSoonNs) + jumpNs) {
        return true;
    }
    const DelayMove& m = inForce(prev, move, packetHostNs);
    bool groupAtD = line > 0 && (m.fromMs() > 0 || packetHostNs >= m.endHostNs());
    return groupAtD && asSoonNs > line + jumpNs;
}

}
