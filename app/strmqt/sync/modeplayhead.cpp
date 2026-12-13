// StrmQt fork: see modeplayhead.h.
#include "modeplayhead.h"

namespace StrmQt {

ModePlayhead::Action ModePlayhead::next(bool haveMode, bool atD, bool headInstant, bool jump)
{
    if (!haveMode) {
        return Action::Stay;
    }
    if (atD && headInstant) {
        return Action::CutToInstant;
    }
    if (!atD && !headInstant) {
        return jump ? Action::JumpOntoD : Action::EaseOntoD;
    }
    return Action::Stay;
}

bool ModePlayhead::jumpEntry(Action action, bool fromInstant)
{
    return action == Action::JumpOntoD && fromInstant;
}

bool ModePlayhead::fromInstant(bool haveMode, bool was, bool instant, bool wantScheduled, bool atD)
{
    if (!haveMode) {
        return false;
    }
    if (instant) {
        return true;
    }
    return was && wantScheduled && !atD;
}

qint64 ModePlayhead::decisionNs(bool atD, qint64 headNs, qint64 newestNs)
{
    return atD || headNs == ModeSwitch::kNone ? newestNs : headNs;
}

qint64 ModePlayhead::cutMarkNs(const std::optional<ModeSwitch::Pair>& pair, qint64 ns)
{
    if (!pair) {
        return ModeSwitch::kNone;
    }
    const std::optional<ModeSwitch> s = ns >= pair->mode.atHostNs ? std::optional<ModeSwitch>(pair->mode) : pair->prev;
    return s ? s->atHostNs : ModeSwitch::kNone;
}

bool ModePlayhead::jumpAt(const std::optional<ModeSwitch::Pair>& pair, qint64 hostNs)
{
    if (!pair) {
        return false;
    }
    const std::optional<ModeSwitch> s
            = hostNs >= pair->mode.atHostNs ? std::optional<ModeSwitch>(pair->mode) : pair->prev;
    return s && s->jump;
}

} // namespace StrmQt
