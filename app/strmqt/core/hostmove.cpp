#include "hostmove.h"
#include "certpin.h"

namespace StrmQt {
namespace HostMove {

DiscoveredHost follow(const QString& storedAddress, int storedSunshinePort, const QString& certFingerprint,
                      const QList<DiscoveredHost>& replies)
{
    if (CertPin::normalize(certFingerprint).isEmpty()) {
        return {};
    }
    const DiscoveredHost* moved = nullptr;
    for (const DiscoveredHost& host : replies) {
        if (host.isNull() || !host.canStream() || !CertPin::matches(certFingerprint, host.fingerprint)) {
            continue;
        }
        bool sameAddress = host.address == storedAddress;
        if (sameAddress && host.sunshinePort == storedSunshinePort) {
            // It is where it was paired; its Sunshine is down, not moved.
            return {};
        }
        // A new port at the same address before a new address.
        if (moved == nullptr || (sameAddress && moved->address != storedAddress)) {
            moved = &host;
        }
    }
    return moved ? *moved : DiscoveredHost();
}

}
}
