#pragma once

#include <QtGlobal>

namespace StrmQt {

// Whether the audio writer holds this player, muted and covered by
// "Syncing…", while it joins players playing together.
//
//  - A player to be played at D is held from the moment it is to be, while
//    it is undecided (its clock, the stream's base or its own delay not known
//    yet), until its first packet at D decides (GlidePlan::isJoiner).
//  - One that is not a joiner is let go at once: it is heard while it moves
//    into step.
//  - A joiner is let go once it plays on the line: in step, with the line
//    within jumpMs of its floor (a player that cannot make D waits, muted,
//    for the host to raise D to it).
//  - Whatever it is, joinTimeoutS after the hold began it is let go;
//    undecided, it is then not a joiner, and plays as soon as it can.
//  - Not to be played at D (D is 0, or a move to 0 has brought it to its
//    floor), it is not held; heard alone a while, it is settled.
//
// Once let go it is not held again this stream: a later change of D is a
// glide, not another wait.
class JoinGate
{
public:
    enum class Joining { Undecided, Joining, NotJoining };

    // Whether the next packet at D decides: not settled and not decided yet.
    bool undecided() const { return !m_Settled && m_Joining == Joining::Undecided; }
    // Decided once, at the first packet at D; ignored once decided or settled.
    void decide(bool joiner);
    bool settled() const { return m_Settled; }
    Joining joining() const { return m_Joining; }

    // One step of the writer; returns whether the player is held now.
    //  wantScheduled: it is to play at D
    //  inStep: it has played at D a while with no jump
    //  atLine: the line is within jumpMs of its floor, or above it
    //  heardAlone: not at D, the host has answered and it has been heard a while
    //  timeoutNs: the host's joinTimeoutS
    bool step(bool wantScheduled, bool inStep, bool atLine, bool heardAlone, qint64 nowNs, qint64 timeoutNs);

private:
    bool m_Settled = false;
    Joining m_Joining = Joining::Undecided;
    bool m_Held = false;
    qint64 m_HeldSince = 0;
};

}
