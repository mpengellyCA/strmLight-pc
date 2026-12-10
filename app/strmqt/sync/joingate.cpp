#include "joingate.h"

namespace StrmQt {

void JoinGate::decide(bool joiner)
{
    if (undecided()) {
        m_Joining = joiner ? Joining::Joining : Joining::NotJoining;
    }
}

bool JoinGate::step(bool wantScheduled, bool inStep, bool atLine, bool heardAlone, qint64 nowNs, qint64 timeoutNs)
{
    if (!m_Settled) {
        if (!wantScheduled) {
            m_Settled = heardAlone;
        } else if (m_Joining == Joining::NotJoining || (m_Joining == Joining::Joining && inStep && atLine)) {
            m_Settled = true;
        }
    }
    bool hold = wantScheduled && !m_Settled;
    if (hold && !m_Held) {
        // The first hold, in any state; not restarted.
        m_Held = true;
        m_HeldSince = nowNs;
    }
    if (hold && nowNs - m_HeldSince > timeoutNs) {
        if (m_Joining == Joining::Undecided) {
            m_Joining = Joining::NotJoining;
        }
        m_Settled = true;
        hold = false;
    }
    return hold;
}

}
