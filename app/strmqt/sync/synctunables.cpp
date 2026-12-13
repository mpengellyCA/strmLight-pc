#include "synctunables.h"

#include <QJsonValue>

#include <algorithm>
#include <climits>
#include <cmath>
#include <optional>

namespace StrmQt {

namespace {

// A number, or a numeric string; nothing when it is neither (or not finite).
std::optional<double> number(const QJsonValue& v)
{
    double n = 0;
    if (v.isDouble()) {
        n = v.toDouble();
    } else if (v.isString()) {
        bool ok = false;
        n = v.toString().trimmed().toDouble(&ok);
        if (!ok) {
            return std::nullopt;
        }
    } else {
        return std::nullopt;
    }
    if (!std::isfinite(n)) {
        return std::nullopt;
    }
    return n;
}

// A whole number as the host's toInt(&ok) would take it; nothing for
// fractions or garbage.
std::optional<qint64> whole(const QJsonValue& v)
{
    auto n = number(v);
    if (!n || *n != std::rint(*n) || std::abs(*n) > double(INT_MAX)) {
        return std::nullopt;
    }
    return qint64(*n);
}

// Seconds in [1, 3600]; outside it is the default.
int windowS(const QJsonValue& v, int def)
{
    auto n = whole(v);
    return !n || *n < 1 || *n > 3600 ? def : int(*n);
}

// A whole number clamped to [lo, hi]; the default when it is not one.
int clamped(const QJsonValue& v, int def, int lo, int hi)
{
    auto n = whole(v);
    return !n ? def : int(std::clamp<qint64>(*n, lo, hi));
}

// Milliseconds in [0, kMaxDelayMs]; too large or small clamps.
int ms(const QJsonValue& v, int def)
{
    return clamped(v, def, 0, SyncTunables::kMaxDelayMs);
}

}

SyncTunables SyncTunables::fromJson(const QJsonObject& json)
{
    const SyncTunables d = defaults();
    SyncTunables t;
    auto r = number(json.value("glideRatePct"));
    t.glideRatePct = r && *r > 0.0 ? std::min(*r, kMaxGlideRatePct) : d.glideRatePct;
    t.aheadMs = ms(json.value("aheadMs"), d.aheadMs);
    t.jumpMs = ms(json.value("jumpMs"), d.jumpMs);
    t.joinTimeoutS = windowS(json.value("joinTimeoutS"), d.joinTimeoutS);
    t.reportWindowS = std::min(kMaxReportWindowS, windowS(json.value("reportWindowS"), d.reportWindowS));
    t.driftMaxPpm = clamped(json.value("driftMaxPpm"), d.driftMaxPpm, 0, 1000);
    t.nackMarginMs = clamped(json.value("nackMarginMs"), d.nackMarginMs, 5, 200);
    t.nudgeMaxFrames = clamped(json.value("nudgeMaxFrames"), d.nudgeMaxFrames, 1, 16);
    t.concealGuardMs = clamped(json.value("concealGuardMs"), d.concealGuardMs, 0, 50);
    t.joinConcealMarginMs = clamped(json.value("joinConcealMarginMs"), d.joinConcealMarginMs, 0, 200);
    t.ptClock = clamped(json.value("ptClock"), d.ptClock, 0, 2);
    t.ptWrap = clamped(json.value("ptWrap"), d.ptWrap, 0, 2);
    t.ptWindowS = clamped(json.value("ptWindowS"), d.ptWindowS, 30, 600);
    t.ptLatencyMs = clamped(json.value("ptLatencyMs"), d.ptLatencyMs, -500, 500);
    t.ptQueueMs = clamped(json.value("ptQueueMs"), d.ptQueueMs, 40, 1000);
    t.ptWarnKbps = clamped(json.value("ptWarnKbps"), d.ptWarnKbps, 1000, 50000);
    t.ptWarnLossPct = clamped(json.value("ptWarnLossPct"), d.ptWarnLossPct, 0, 50);
    t.ptConceal = clamped(json.value("ptConceal"), d.ptConceal, 0, 1);
    return t;
}

}
