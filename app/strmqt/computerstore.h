#pragma once

#include "backend/nvcomputer.h"
#include "core/streampairer.h"

#include <memory>
#include <mutex>

// StrmQt fork: StrmLight's one Sunshine host. Moonlight's ComputerManager
// (its host list, mDNS polling, STUN and connection tests) is not used:
// StrmLight streams from one StrmQt only, so the paired NvComputer is kept
// in StrmLight's own settings, under strmqt/computer.
namespace ComputerStore {

// The stored computer; null when none is stored.
std::shared_ptr<NvComputer> load();

void save(const NvComputer& computer);

void forget();

// What polling the stored Sunshine found.
struct Poll
{
    enum Kind {
        // It answered, as the stored Sunshine (same uuid), paired.
        Paired,
        // It answered as the stored Sunshine, but does not know this client
        // any more, or presents another certificate than the one pinned.
        NotPaired,
        // Something else answers there (another uuid).
        OtherHost,
        // Nothing answered.
        Offline,
    };

    Kind kind = Offline;
    // The answer, to fold into the stored computer; set unless Offline.
    std::shared_ptr<NvComputer> polled;
    QString detail;
};

// Asks the Sunshine at `computer`'s manual address for its serverinfo, over
// HTTPS with the pinned certificate. Blocks; off the main thread.
Poll poll(const NvComputer& computer);

// Same, at another address and port (following a moved StrmQt).
Poll pollAt(const NvComputer& computer, const QString& host, int port);

// The SHA-256 of the certificate pinned for `computer`, lowercase hex.
QString pinnedFingerprint(const NvComputer& computer);

}
