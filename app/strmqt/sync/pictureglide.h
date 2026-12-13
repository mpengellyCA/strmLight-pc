#pragma once

#include "glideplan.h"
#include "modeswitch.h"

#include <QtGlobal>

#include <optional>

namespace StrmQt {

// How far behind capture the picture is shown, eased toward where it should
// be so it never jumps: frame pacing a little slower while the delay grows, a
// little faster while it shrinks, at most rateFor() of the capture time
// between frames. The target jumps (the picture lines up with the player's
// own sound once that is measured, lets go of it when nothing plays, takes D
// on joining), the picture does not. One per picture stream, on the thread
// that releases frames.
class PictureGlide
{
public:
    // The picture may move this much faster than the sound's glide rate, so
    // a picture following the sound's line is never held back by this.
    static constexpr double kRateMargin = 1.5;
    // Capture time counted between two frames at most: after a gap the
    // picture still glides.
    static constexpr qint64 kMaxStepNs = 100'000'000LL;

    // The picture's pace: the sound's glide rate (percent, clamped as
    // DelayMove's) with the margin.
    static double rateFor(double glideRatePct);

    // The delay (ns) to show the frame captured at capturedNs with, moved
    // from the last one's toward targetNs (0: as soon as it can) by at most
    // `rate` of the capture time since it. The first frame starts at 0.
    qint64 delayNs(qint64 targetNs, qint64 capturedNs, double rate);
    qint64 appliedNs() const { return m_AppliedNs; }

    // Puts the picture's delay at `appliedNs` (0 at least) at once, for a
    // switch of the host's modes: the next frame starts from there, with no
    // step for the capture time before it.
    void set(qint64 appliedNs);

    // What a frame does with the host's instant/synced switches
    // (ModeSwitch): Glide as today (always with no mode), Instant (shown as
    // soon as it can, the delay set to 0), or Jump (the delay set to its
    // target at once: a synced frame under a switch that says jump, the
    // picture having shown instant frames since it was last synced).
    enum class Step {
        Glide,
        Instant,
        Jump,
    };
    // The step for the frame captured at capturedNs; shownInstant: an
    // instant frame since the last synced one.
    static Step step(const std::optional<ModeSwitch::Pair>& modes, qint64 capturedNs, bool shownInstant);
    // shownInstant after a frame: set by an instant one, cleared by a synced
    // one and without a mode.
    static bool shownInstant(const std::optional<ModeSwitch::Pair>& modes, Step step);
    // Whether a Jump may put the picture onto D: only while its sound is on
    // D's path too, so the two jump together. The writer has a plan with a
    // measured floor, and the sound is not passing through on an output of
    // its own. Else the picture glides, as its sound does.
    static bool canJump(const GlidePlan* plan, bool soundPassing);
    // Where a Jump puts the picture for capturedNs: the plan's own target at
    // D; with the sound not at D yet (it jumps on its own turn), the floored
    // line it jumps onto; with no plan, targetNs.
    static qint64 jumpTargetNs(const GlidePlan* plan, qint64 capturedNs, qint64 targetNs);
    // Whether the frames queued are let go at once (a switch from synced to
    // instant): the head is synced and the newest queued is instant. Never
    // with no mode. Released, not dropped: the decoder's reference chain
    // needs every frame.
    static bool releaseQueued(const std::optional<ModeSwitch::Pair>& modes, qint64 headCapturedNs,
                              qint64 newestCapturedNs);

private:
    qint64 m_AppliedNs = 0;
    qint64 m_LastCapturedNs = 0;
    bool m_Started = false;
};

}
