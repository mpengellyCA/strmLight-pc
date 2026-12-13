#pragma once

#include <QtGlobal>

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

private:
    qint64 m_AppliedNs = 0;
    qint64 m_LastCapturedNs = 0;
    bool m_Started = false;
};

}
