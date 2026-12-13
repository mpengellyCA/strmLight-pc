#pragma once

#include "delaymove.h"

#include <QJsonValue>

#include <optional>
#include <vector>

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
// The `target` of the host's sync answer (report v4): what the picture should
// follow. Each part is empty when not known.
struct PictureTarget
{
    std::optional<int> pictureMs;
    std::optional<bool> lipSync;

    // Tolerant: pictureMs a JSON number 0..60000 (truncated toward zero),
    // lipSync a bool, each on its own; not an object: no target (an older
    // host).
    static std::optional<PictureTarget> fromJson(const QJsonValue& json);
};

// An instance is the plan one audio writer follows, published for the
// picture so it follows the same D(t).
class GlidePlan
{
public:
    GlidePlan(std::optional<DelayMove> prev, const DelayMove& move, qint64 asSoonNs, bool scheduled,
              std::optional<DelayMove> ease = std::nullopt);

    // The steepest D may move over capture time (k = 1/s - 1) while it rises
    // (s = 0.97) and while it falls (s = 1.03, the magnitude): the
    // time-stretch plays no further, so the line and the ease together never
    // ask for more.
    static const double kMaxRiseSlope;
    static const double kMaxFallSlope;
    // A re-based ease that rounds to under a ms is none: the writer's nudges
    // close that.
    static constexpr qint64 kRebaseNs = 500'000LL;
    // An ease never starts further off the line than this: so far off, the
    // sound is not continuous anyway, and the writer's jump puts it on the
    // line.
    static constexpr qint64 kMaxEaseNs = 2'000'000'000LL;

    std::optional<DelayMove> prev;
    DelayMove move;
    // This player's floor; negative while it is still being measured, when
    // there is none.
    qint64 asSoonNs;
    // Whether the writer plays at D (true) or as soon as it can.
    bool scheduled;
    // This player's own way onto the line, or none: a move of what it is off
    // the line (ms, toMs 0), from where its sound was heard when it came to
    // play at D or the line under it changed (easeAfter), glided away at the
    // glide rate so the sound and the picture slide into step rather than
    // jump. It waits while the line glides the same way, so the two together
    // stay within the stretch's 3 %.
    std::optional<DelayMove> ease;

    // The floored line, and this player's ease onto it.
    qint64 delayNs(qint64 packetHostNs) const;
    // Content speed: the line's and the ease's together,
    // s = 1 / (1 + k_line + k_ease), within 0.97..1.03.
    double speed(qint64 packetHostNs) const;
    bool atFloor(qint64 packetHostNs) const;
    // Whether the delay the writer takes blocks at is still about this
    // player's own sound's arrival: easing onto the line, or with the line at
    // its floor, under it or less than kSettleAboveFloorNs over it (a start's
    // rising line, a fall to it, a D close to it). StrmQtAudio then conceals a
    // block only once it could have come (Android 0.9.5-rc5).
    bool settling(qint64 packetHostNs) const;
    // How far over its floor the line must be before the delay published
    // leaves StrmQtAudio room to conceal by due alone.
    static constexpr qint64 kSettleAboveFloorNs = 100'000'000LL;
    // What the ease still keeps the player off the line (ns, either side) at
    // packetHostNs; 0 with none.
    qint64 easeNs(qint64 packetHostNs) const;
    // Whether the ease has brought the player onto the line by packetHostNs
    // (true with none).
    bool easedIn(qint64 packetHostNs) const;
    // The ease's own clock at packetHostNs: its atHostNs plus the capture
    // time since then that it was let run. It runs at its own pace except
    // while the line glides the same way, when it takes only what the stretch
    // has left (easeShare). A pure function of the plan, so the sound and the
    // picture agree on it for any capture time.
    qint64 easeClockNs(qint64 packetHostNs) const;

    // The share (0..1) of its own pace an ease of slope kEase may go at while
    // the line slopes kLine: all of it when the line holds or goes the other
    // way, else only what keeps |k_line + k_ease| within the stretch's 3 %.
    static double easeShare(double kLine, double kEase);
    // The ease that starts a player heard fromNs behind capture on a line
    // (floored) at lineNs, at packetHostNs: none within jumpNs (the nudges
    // close it), nor from further off than kMaxEaseNs.
    // Where an ease onto D starts for a player heard heardNs behind capture as
    // soon as it can: there plus holdNs (what the stretch holds once it
    // starts), never under floorNs, the least delay the writer can play at D
    // (-1: none known); -1 when nothing is heard.
    static qint64 easeStartNs(qint64 heardNs, qint64 holdNs, qint64 floorNs);
    static std::optional<DelayMove> easeOnto(qint64 fromNs, qint64 lineNs, qint64 packetHostNs, qint64 jumpNs,
                                             double ratePct);
    // The ease a player at D follows at packetHostNs when the line under it
    // may have changed. followed: the plan it played its last packet by (none:
    // not following a line at D, so no ease: coming to D eases on its own
    // way). The same moves: its ease as it is. Another pair (a TV switched
    // back on, the host's solo or re-sync move, its own glide down replaced,
    // a new group move): from where it is heard now on the old plan, its old
    // ease in that, onto the new line; the old ease is dropped, the new one
    // holds it, so it is never counted twice and a change of line is never a
    // jump.
    static std::optional<DelayMove> easeAfter(const GlidePlan* followed, const std::optional<DelayMove>& prev,
                                              const DelayMove& move, qint64 asSoonNs, qint64 packetHostNs,
                                              double ratePct);
    // Whether two moves (either none) are the same move.
    static bool sameMove(const std::optional<DelayMove>& a, const std::optional<DelayMove>& b);

    // The picture's delay behind capture while the sound plays as soon as it
    // can: the sound's own measured delay (lipSyncNs, its route's offset in
    // it); 0 for none: a plan at D holds the picture by D instead, and with no
    // sound playing (no plan) or no delay known the picture shows as soon as
    // it can.
    static qint64 aloneDelayNs(const GlidePlan* plan, qint64 lipSyncNs);
    // Where the picture goes for what was captured at packetHostNs (ns behind
    // capture; 0 for as soon as it can), before PictureGlide eases toward it:
    //  - a plan at D: the plan's line, whatever the host's target says;
    //  - a target with lipSync: the player's own measured sound delay
    //    (ownSoundNs, fresher than the host's), else the target's pictureMs,
    //    else 0;
    //  - a target without lipSync, pictureMs 0 or not known: 0;
    //  - a target without lipSync, pictureMs above 0 (grouped, not at D yet,
    //    so its sound plays as soon as it can): that sound's delay, its own
    //    figure, else its floor, else 0; never the group's D nor the line;
    //  - no target (an older host): aloneDelayNs with the `playing`-gated
    //    lipSyncNs.
    static qint64 pictureTargetNs(const GlidePlan* plan, qint64 packetHostNs, const std::optional<PictureTarget>& target,
                                  qint64 ownSoundNs, qint64 lipSyncNs);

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

private:
    std::vector<qint64> lineCuts(qint64 from, qint64 to) const;
    qint64 floorCrossNs(const DelayMove& m, qint64 end) const;
    double lineSlope(qint64 packetHostNs) const;
    double easeSlope() const;
};

}
