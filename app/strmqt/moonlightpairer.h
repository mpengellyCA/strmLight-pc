#pragma once

#include "core/streampairer.h"

#include "backend/nvcomputer.h"

#include <memory>
#include <mutex>

// StrmQt fork: Moonlight's own pairing, as the host list does it, against
// the StrmQt host's Sunshine, with the code on screen as the PIN instead of
// a random one. Nothing is stored here: the computer paired is kept for the
// launcher to store once StrmQt has vouched for it (pairedComputer()).
class MoonlightPairer : public StrmQt::StreamPairer
{
public:
    Outcome pair(const QString& host, int port, const QString& pin) override;

    // The computer the last successful pair() paired with, its certificate pinned.
    std::shared_ptr<NvComputer> pairedComputer();

private:
    std::mutex m_Mutex;
    std::shared_ptr<NvComputer> m_Paired;
};
