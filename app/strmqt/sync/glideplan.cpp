#include "glideplan.h"

#include "synctunables.h"

#include <QJsonObject>

#include <algorithm>
#include <cmath>
#include <limits>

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

std::optional<PictureTarget> PictureTarget::fromJson(const QJsonValue& json)
{
    if (!json.isObject()) {
        return std::nullopt;
    }
    QJsonObject o = json.toObject();
    PictureTarget t;
    QJsonValue p = o.value("pictureMs");
    if (p.isDouble()) {
        double v = p.toDouble();
        if (std::isfinite(v) && v >= 0 && v <= 60000) {
            t.pictureMs = int(v);
        }
    }
    QJsonValue l = o.value("lipSync");
    if (l.isBool()) {
        t.lipSync = l.toBool();
    }
    return t;
}

const double GlidePlan::kMaxRiseSlope = 1.0 / (1.0 - SyncTunables::kMaxGlideRatePct / 100.0) - 1.0;
const double GlidePlan::kMaxFallSlope = 1.0 - 1.0 / (1.0 + SyncTunables::kMaxGlideRatePct / 100.0);

GlidePlan::GlidePlan(std::optional<DelayMove> prev, const DelayMove& move, qint64 asSoonNs, bool scheduled,
                     std::optional<DelayMove> ease)
    : prev(std::move(prev)), move(move), asSoonNs(asSoonNs), scheduled(scheduled), ease(std::move(ease))
{
}

qint64 GlidePlan::delayNs(qint64 packetHostNs) const
{
    return delayNsFor(prev, move, packetHostNs, asSoonNs) + easeNs(packetHostNs);
}

double GlidePlan::speed(qint64 packetHostNs) const
{
    if (!ease) {
        return speedFor(prev, move, packetHostNs, asSoonNs);
    }
    double kLine = lineSlope(packetHostNs);
    qint64 clock = easeClockNs(packetHostNs);
    double kEase = ease->gliding(clock) ? easeSlope() * easeShare(kLine, easeSlope()) : 0.0;
    if (kEase == 0.0) {
        return speedFor(prev, move, packetHostNs, asSoonNs);
    }
    return 1.0 / (1.0 + kLine + kEase);
}

bool GlidePlan::settling(qint64 packetHostNs) const
{
    return ease.has_value() || (asSoonNs >= 0 && lineNs(prev, move, packetHostNs) <= asSoonNs + kSettleAboveFloorNs);
}

qint64 GlidePlan::easeStartNs(qint64 heardNs, qint64 holdNs, qint64 floorNs)
{
    if (heardNs < 0) {
        return -1;
    }
    return std::max(heardNs + holdNs, floorNs);
}

qint64 GlidePlan::easeNs(qint64 packetHostNs) const
{
    return ease ? roundHalfUp(ease->delayAtMs(easeClockNs(packetHostNs)) * 1'000'000.0) : 0;
}

bool GlidePlan::easedIn(qint64 packetHostNs) const
{
    return !ease || easeClockNs(packetHostNs) >= ease->endHostNs();
}

qint64 GlidePlan::easeClockNs(qint64 packetHostNs) const
{
    if (!ease || packetHostNs <= ease->atHostNs() || ease->fromMs() == ease->toMs()) {
        return packetHostNs;
    }
    double kEase = easeSlope();
    qint64 end = ease->endHostNs();
    std::vector<qint64> cuts = lineCuts(ease->atHostNs(), packetHostNs);
    double ran = 0;
    qint64 from = ease->atHostNs();
    for (size_t i = 0; i <= cuts.size(); i++) {
        qint64 to = i < cuts.size() ? cuts[i] : packetHostNs;
        if (to <= from) {
            continue;
        }
        qint64 mid = from + (to - from) / 2;
        ran += easeShare(lineSlope(mid), kEase) * double(to - from);
        from = to;
        if (double(ease->atHostNs()) + ran >= double(end)) {
            return end;
        }
    }
    return ease->atHostNs() + roundHalfUp(ran);
}

std::vector<qint64> GlidePlan::lineCuts(qint64 from, qint64 to) const
{
    std::vector<qint64> cuts;
    for (const DelayMove* m : {prev ? &*prev : nullptr, &move}) {
        if (!m) {
            continue;
        }
        qint64 end = m->endHostNs();
        for (qint64 c : {m->atHostNs(), end, floorCrossNs(*m, end)}) {
            if (c > from && c < to) {
                cuts.push_back(c);
            }
        }
    }
    std::sort(cuts.begin(), cuts.end());
    return cuts;
}

qint64 GlidePlan::floorCrossNs(const DelayMove& m, qint64 end) const
{
    constexpr qint64 kNone = std::numeric_limits<qint64>::min();
    if (asSoonNs < 0 || m.fromMs() == m.toMs()) {
        return kNone;
    }
    double floorMs = double(asSoonNs) / 1e6;
    if (floorMs <= std::min(m.fromMs(), m.toMs()) || floorMs >= std::max(m.fromMs(), m.toMs())) {
        return kNone;
    }
    double k = 1.0 / m.speedAt(m.atHostNs()) - 1.0;
    qint64 at = m.atHostNs() + roundHalfUp((floorMs - m.fromMs()) / k * 1e6);
    return at < end ? at : kNone;
}

double GlidePlan::lineSlope(qint64 packetHostNs) const
{
    return 1.0 / speedFor(prev, move, packetHostNs, asSoonNs) - 1.0;
}

double GlidePlan::easeSlope() const
{
    return 1.0 / ease->speedAt(ease->atHostNs()) - 1.0;
}

double GlidePlan::easeShare(double kLine, double kEase)
{
    if (kEase == 0.0 || kLine == 0.0 || (kLine > 0) != (kEase > 0)) {
        return 1.0;
    }
    double room = (kEase > 0 ? kMaxRiseSlope : kMaxFallSlope) - std::abs(kLine);
    return std::max(0.0, std::min(1.0, room / std::abs(kEase)));
}

std::optional<DelayMove> GlidePlan::easeOnto(qint64 fromNs, qint64 lineNs, qint64 packetHostNs, qint64 jumpNs,
                                             double ratePct)
{
    qint64 off = fromNs - lineNs;
    if (std::abs(off) <= jumpNs || std::abs(off) > kMaxEaseNs) {
        return std::nullopt;
    }
    return DelayMove(int(roundHalfUp(double(off) / 1e6)), 0, packetHostNs, ratePct);
}

std::optional<DelayMove> GlidePlan::easeAfter(const GlidePlan* followed, const std::optional<DelayMove>& prev,
                                              const DelayMove& move, qint64 asSoonNs, qint64 packetHostNs,
                                              double ratePct)
{
    if (!followed) {
        return std::nullopt;
    }
    if (sameMove(followed->prev, prev) && sameMove(followed->move, move)) {
        return followed->ease;
    }
    return easeOnto(followed->delayNs(packetHostNs), delayNsFor(prev, move, packetHostNs, asSoonNs), packetHostNs,
                    kRebaseNs, ratePct);
}

bool GlidePlan::sameMove(const std::optional<DelayMove>& a, const std::optional<DelayMove>& b)
{
    if (!a || !b) {
        return a.has_value() == b.has_value();
    }
    return *a == *b;
}

qint64 GlidePlan::aloneDelayNs(const GlidePlan* plan, qint64 lipSyncNs)
{
    return plan && !plan->scheduled && lipSyncNs > 0 ? lipSyncNs : 0;
}

qint64 GlidePlan::pictureTargetNs(const GlidePlan* plan, qint64 packetHostNs,
                                  const std::optional<PictureTarget>& target, qint64 ownSoundNs, qint64 lipSyncNs)
{
    if (plan && plan->scheduled) {
        return plan->delayNs(packetHostNs);
    }
    if (!target) {
        return aloneDelayNs(plan, lipSyncNs);
    }
    qint64 targetNs = target->pictureMs && *target->pictureMs > 0 ? qint64(*target->pictureMs) * 1'000'000LL : 0;
    if (target->lipSync == true) {
        return ownSoundNs > 0 ? ownSoundNs : targetNs;
    }
    if (targetNs == 0) {
        return 0;
    }
    if (ownSoundNs > 0) {
        return ownSoundNs;
    }
    return plan && plan->asSoonNs >= 0 ? plan->asSoonNs : 0;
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
