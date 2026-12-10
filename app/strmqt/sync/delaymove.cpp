#include "delaymove.h"
#include "synctunables.h"

#include <QJsonValue>

#include <cmath>
#include <limits>

namespace StrmQt {

namespace {

constexpr double kMaxRatePct = SyncTunables::kMaxGlideRatePct;

double clampedRate(double ratePct)
{
    if (!(ratePct > 0.0)) { // also catches NaN
        return kMaxRatePct / 100.0;
    }
    return std::min(ratePct, kMaxRatePct) / 100.0;
}

}

DelayMove::DelayMove(int fromMs, int toMs, qint64 atHostNs, double ratePct)
    : m_FromMs(fromMs), m_ToMs(toMs), m_AtHostNs(atHostNs), m_RatePct(ratePct)
{
}

DelayMove DelayMove::hold(int ms)
{
    return DelayMove(ms, ms, 0, kMaxRatePct);
}

double DelayMove::speedOf() const
{
    if (m_ToMs == m_FromMs) {
        return 1.0;
    }
    double r = clampedRate(m_RatePct);
    return m_ToMs > m_FromMs ? 1.0 - r : 1.0 + r;
}

double DelayMove::slopeOf() const
{
    return 1.0 / speedOf() - 1.0;
}

qint64 DelayMove::endHostNs() const
{
    if (m_ToMs == m_FromMs) {
        return m_AtHostNs;
    }
    double k = std::abs(slopeOf());
    qint64 length = std::llround(std::abs(double(m_ToMs) - m_FromMs) * 1e6 / k);
    // Saturates rather than overflow for a move at the very end of time.
    if (m_AtHostNs > std::numeric_limits<qint64>::max() - length) {
        return std::numeric_limits<qint64>::max();
    }
    return m_AtHostNs + length;
}

bool DelayMove::gliding(qint64 hostNs) const
{
    return hostNs >= m_AtHostNs && hostNs < endHostNs();
}

double DelayMove::speedAt(qint64 hostNs) const
{
    return gliding(hostNs) ? speedOf() : 1.0;
}

double DelayMove::delayAtMs(qint64 hostNs) const
{
    if (hostNs < m_AtHostNs || m_ToMs == m_FromMs) {
        return hostNs < m_AtHostNs ? m_FromMs : m_ToMs;
    }
    if (hostNs >= endHostNs()) {
        return m_ToMs;
    }
    return m_FromMs + slopeOf() * double(hostNs - m_AtHostNs) / 1e6;
}

std::optional<DelayMove> DelayMove::fromJson(const QJsonObject& json)
{
    QJsonValue from = json.value("fromMs");
    QJsonValue to = json.value("toMs");
    if (!from.isDouble() || !to.isDouble()) {
        return std::nullopt;
    }
    QJsonValue at = json.value("atHostNs");
    qint64 atNs = 0;
    if (at.isString()) {
        bool ok = false;
        atNs = at.toString().trimmed().toLongLong(&ok);
        if (!ok) {
            return std::nullopt;
        }
    } else if (at.isDouble()) {
        // A double only carries 53 bits: take it when it is an exact integer.
        double d = at.toDouble();
        if (d != std::rint(d) || std::abs(d) >= 9007199254740992.0) {
            return std::nullopt;
        }
        atNs = qint64(d);
    } else {
        return std::nullopt;
    }
    double rate = kMaxRatePct;
    QJsonValue r = json.value("ratePct");
    if (r.isDouble() && r.toDouble() > 0.0) {
        rate = std::min(r.toDouble(), kMaxRatePct);
    }
    // Java's Number.intValue() truncates; so does this cast. Out-of-range
    // delays are the caller's to reject (SyncTunables::kMaxDelayMs).
    return DelayMove(int(from.toDouble()), int(to.toDouble()), atNs, rate);
}

bool DelayMove::operator==(const DelayMove& other) const
{
    return m_FromMs == other.m_FromMs && m_ToMs == other.m_ToMs && m_AtHostNs == other.m_AtHostNs
           && m_RatePct == other.m_RatePct;
}

}
