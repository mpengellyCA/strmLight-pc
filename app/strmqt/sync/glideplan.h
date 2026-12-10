#pragma once

#include "delaymove.h"

#include <optional>

namespace StrmQt {

// What the delay D is for a sound sample or picture, by its host capture
// time: the group's line, the host's scheduled DelayMoves, the same for every
// player, floored at this player's own as-soon delay (how late it is heard
// when it plays as soon as it can), which it cannot beat.
//
// Above its floor, a player is exactly on the group's line, at the line's
// speed (at most 3 % off while it glides). At or below it, the player plays
// as soon as it can, at 1x: at the start of play it joins the line as the
// line rises past its floor (the short echo meanwhile is accepted), and a
// move to 0 brings it down the line to its floor, from where it plays at its
// own pace.
//
// Two moves are in force at once around a change: the host's answer carries
// the one before (prev), which holds for what was captured before the new
// move's atHostNs. The host makes a new move only once the previous one has
// taken effect, and computes it from the line there, so the line is
// continuous and so is every player's D.
//
// An instance is the plan one audio writer follows, published for the
// picture so it follows the same D(t).
class GlidePlan
{
public:
    GlidePlan(std::optional<DelayMove> prev, const DelayMove& move, qint64 asSoonNs, bool scheduled);

    std::optional<DelayMove> prev;
    DelayMove move;
    // This player's floor; negative while it is still being measured, when
    // there is none.
    qint64 asSoonNs;
    // Whether the writer plays at D (true) or as soon as it can.
    bool scheduled;

    qint64 delayNs(qint64 packetHostNs) const;
    double speed(qint64 packetHostNs) const;
    bool atFloor(qint64 packetHostNs) const;

    // Whether what was captured at packetHostNs falls under prev rather than
    // move.
    static bool underPrev(const std::optional<DelayMove>& prev, const DelayMove& move, qint64 packetHostNs);
    // The group's line: D (ns) of the move in force of the two, the same on
    // every player.
    static qint64 lineNs(const std::optional<DelayMove>& prev, const DelayMove& move, qint64 packetHostNs);
    // Delay (ns) this packet is due behind the host: the line, floored at
    // this player's own delay when known.
    static qint64 delayNsFor(const std::optional<DelayMove>& prev, const DelayMove& move, qint64 packetHostNs,
                             qint64 asSoonNs);
    // Whether the line is at or below this player's floor, so it plays as
    // soon as it can; false with no floor.
    static bool atFloor(const std::optional<DelayMove>& prev, const DelayMove& move, qint64 packetHostNs,
                        qint64 asSoonNs);
    // Content speed for the packet: the line's, 1 while the player sits at
    // its floor.
    static double speedFor(const std::optional<DelayMove>& prev, const DelayMove& move, qint64 packetHostNs,
                           qint64 asSoonNs);
    // Content speed of one move alone, 1 when not gliding: the line's, with
    // no floor.
    static double speedFor(const DelayMove& move, qint64 packetHostNs);
    // Whether the line has come within jumpNs of this player's floor (or past
    // it), so the player plays on the line.
    static bool lineAtFloor(const std::optional<DelayMove>& prev, const DelayMove& move, qint64 packetHostNs,
                            qint64 asSoonNs, qint64 jumpNs);
    // Whether a player whose first scheduled packet was captured at
    // packetHostNs joins players it is out of step with by more than nudges
    // can close, so it is muted (JoinGate) until it plays on the line:
    //  - the line is more than jumpNs above its floor: it jumps to the line;
    //  - or the group is already at a D above 0 (the move in force started
    //    from above 0, or has finished), and its floor is more than jumpNs
    //    above the line: it plays at its floor until the host raises D to it.
    // Any other player is heard: it plays at its floor until the line reaches
    // it, which at the start of play, mid 0 -> D glide, is the accepted echo.
    static bool isJoiner(const std::optional<DelayMove>& prev, const DelayMove& move, qint64 packetHostNs,
                         qint64 asSoonNs, qint64 jumpNs);
};

}
