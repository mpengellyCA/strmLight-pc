// StrmQt fork: see modeswitch.h.
#include "modeswitch.h"

#include <cmath>

namespace StrmQt {

std::optional<ModeSwitch> ModeSwitch::fromJson(const QJsonObject& json)
{
    const QJsonValue synced = json.value("synced");
    if (!synced.isBool()) {
        return std::nullopt;
    }
    const QJsonValue at = json.value("atHostNs");
    qint64 atNs;
    if (at.isString()) {
        bool ok = false;
        atNs = at.toString().trimmed().toLongLong(&ok);
        if (!ok) {
            return std::nullopt;
        }
    }
    else if (at.isDouble()) {
        const double d = at.toDouble();
        if (d != std::rint(d) || std::abs(d) >= 9007199254740992.0) {
            return std::nullopt;
        }
        atNs = qint64(d);
    }
    else {
        return std::nullopt;
    }
    return ModeSwitch{synced.toBool(), atNs, json.value("jump") == QJsonValue(true)};
}

bool ModeSwitch::instantAt(const std::optional<ModeSwitch>& prev, const std::optional<ModeSwitch>& mode,
                           qint64 hostNs)
{
    if (!mode) {
        return false;
    }
    if (hostNs >= mode->atHostNs) {
        return !mode->synced;
    }
    return prev && !prev->synced;
}

bool ModeSwitch::instantAt(const std::optional<Pair>& pair, qint64 hostNs)
{
    return pair && instantAt(pair->prev, pair->mode, hostNs);
}

} // namespace StrmQt
