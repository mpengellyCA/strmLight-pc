#pragma once

#include <QtGlobal>

namespace StrmQt {

// The audio writer's small decisions, shared with the host's own sound
// (UDP 8340, a later plan), which adds the rest of the Android client's
// CaptureSchedule.
namespace CaptureSchedule {

// One turn of the writer before a block whose next frame would be heard
// errorNs after it is due (positive late): frames to skip (positive), frames
// of silence to wait (negative; the writer writes at most one silence chunk a
// turn), or -1..1 when it is no jump and the block plays, nudges taking the
// rest. While resync, any error of 2 ms or more is a jump, whatever jumpNs
// says.
int jumpFrames(qint64 errorNs, int rate, qint64 jumpNs, bool resync);
// Whether the writer's next turn still resyncs after one gave jumpFrames: an
// early jump is waited out a silence chunk at a time, and is a resync until
// it is done, so it ends within 2 ms rather than at jumpMs.
inline bool stillResyncing(int jumpFrames) { return jumpFrames < -1; }
// Whether silence the writer writes at D because the next block is not in
// yet makes the next block a resync: for the host's sound, yes; Moonlight's
// sound keeps its nudges, which take such a slip out in about a second.
inline bool starvedResyncs(bool onHostSound) { return onHostSound; }
// Whether the writer may decide at this packet at D whether the player joins
// others it is out of step with (JoinGate::decide): not on Moonlight's sound
// while the host's own is still starting.
inline bool mayDecideJoin(bool onHostSound, bool hostSoundStarting) { return onHostSound || !hostSoundStarting; }

}

}
