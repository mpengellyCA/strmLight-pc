// StrmQt fork: one switch of the host's sound between synced and instant.
// A port of ModeSwitch.java in StrmLight for Android (0.9.5-rc6).
//
// Synced: on the shared line, D behind capture. Instant: as soon as it can
// play. A switch holds for sound captured at or after atHostNs; jump matters
// only on a switch to synced (true: onto the line at once, false: eased onto
// it).
#pragma once

#include <QJsonObject>
#include <QtGlobal>

#include <limits>
#include <optional>

namespace StrmQt {

struct ModeSwitch
{
    // Java's Long.MIN_VALUE: no time.
    static constexpr qint64 kNone = std::numeric_limits<qint64>::min();

    bool synced = true;
    qint64 atHostNs = 0;
    bool jump = false;

    bool operator==(const ModeSwitch& o) const
    {
        return synced == o.synced && atHostNs == o.atHostNs && jump == o.jump;
    }
    bool operator!=(const ModeSwitch& o) const { return !(*this == o); }

    // A mode and the switch before it, read and replaced as one (below).
    struct Pair;

    // Tolerant: none when synced or atHostNs is missing or garbage. atHostNs
    // as a string, or a whole number under 2^53.
    static std::optional<ModeSwitch> fromJson(const QJsonObject& json);

    // Whether sound captured at hostNs plays instant. No mode is synced;
    // prev applies before mode.atHostNs, mode from it, and no prev is synced.
    static bool instantAt(const std::optional<ModeSwitch>& prev, const std::optional<ModeSwitch>& mode, qint64 hostNs);
    static bool instantAt(const std::optional<Pair>& pair, qint64 hostNs);
};

struct ModeSwitch::Pair
{
    std::optional<ModeSwitch> prev;
    ModeSwitch mode;
};

} // namespace StrmQt
