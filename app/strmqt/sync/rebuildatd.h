#pragma once

#include <QtGlobal>

namespace StrmQt {

// A sink rebuilt while the player plays at D (the device went away, or
// another rate or layout) stays at D: the audio writer's decision, kept here
// so it can be tested.
//
// A new sink has no presented time until it has played a little, and with
// none the writer cannot schedule. Until the new sink says when it plays, the
// writer writes silence, keeps its packet and drops nothing, still at D; then
// it goes straight to D by the early resync. The new sink is muted until its
// first packet at D plays.
//
// The wait ends at once when D is no longer wanted (a move to 0, the host's
// clock lost), and after kMaxWaitNs however it stands: a sink that never says
// when it plays is heard as soon as it can, never silent for good. One for
// the writer thread.
class RebuildAtD
{
public:
    // The longest the writer waits at D, in silence, for a new sink's first
    // presented time.
    static constexpr qint64 kMaxWaitNs = 1'000'000'000LL;

    // The sink was rebuilt at nowNs; atD whether the writer was playing at D.
    void rebuilt(bool atD, qint64 nowNs);
    // This turn of the writer: whether it waits at D, writing silence and
    // keeping its packet, for the new sink's first presented time (haveTime
    // false). canSchedule is everything else playing at D needs (D wanted,
    // the host's clock, a floor): without it the wait is over.
    bool waits(bool canSchedule, bool haveTime, qint64 nowNs);
    // Whether the new sink stays muted: rebuilt at D, and its first packet at
    // D not played yet.
    bool muted() const { return m_Pending; }
    // The first packet at D on the new sink plays now: heard from here.
    void played() { m_Pending = false; }

private:
    bool m_Pending = false;
    qint64 m_SinceNs = 0;
};

}
