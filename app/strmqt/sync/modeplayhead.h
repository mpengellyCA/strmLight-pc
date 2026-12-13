// StrmQt fork: what the audio writer does with the host's instant/synced
// switches (ModeSwitch) at the block it plays next: stay as it is, cut from
// D to instant, or go onto D at once (jump) or at the glide rate (ease).
// Pure, so the writer's one decision per turn is tested here. A port of
// ModePlayhead.java in StrmLight for Android (0.9.5-rc6).
#pragma once

#include "modeswitch.h"

namespace StrmQt {

class ModePlayhead
{
public:
    enum class Action {
        Stay,
        CutToInstant,
        JumpOntoD,
        EaseOntoD,
    };

    // The action for the head block. haveMode false (the host sent no
    // mode): Stay always, today's behaviour. atD: the writer plays at D now;
    // headInstant: the head block is instant; jump: the switch that applies
    // to it says jump (jumpAt).
    static Action next(bool haveMode, bool atD, bool headInstant, bool jump);

    // Whether an entry onto D goes onto the line at once: only a switch from
    // instant (the writer played instant since it last played at D) that
    // says jump. A synced switch's jump outlives its mark: a join, a move
    // from 0, or a source switch under it still eases.
    static bool jumpEntry(Action action, bool fromInstant);

    // fromInstant after a turn: set by an instant turn; cleared without a
    // mode, at D, and by a synced turn as soon as it can that wants no D.
    static bool fromInstant(bool haveMode, bool was, bool instant, bool wantScheduled, bool atD);

    // The capture time the switches are read at this turn. At D the newest
    // block queued (the queue holds about D of sound: by the head a cut to
    // instant would come D after its mark); as soon as it can, the head (the
    // newest when none is in). ModeSwitch::kNone: nothing yet.
    static qint64 decisionNs(bool atD, qint64 headNs, qint64 newestNs);

    // Where a cut to instant at ns goes to: the mark of the switch that holds
    // there (mode from its mark, prev before it); kNone when that is a
    // missing prev.
    static qint64 cutMarkNs(const std::optional<ModeSwitch::Pair>& pair, qint64 ns);

    // The jump of the switch that holds at hostNs; false with neither.
    static bool jumpAt(const std::optional<ModeSwitch::Pair>& pair, qint64 hostNs);
};

} // namespace StrmQt
