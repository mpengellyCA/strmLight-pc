#pragma once

#include "discovery.h"

namespace StrmQt {

// StrmQt's Sunshine may not be where StrmLight paired it: StrmQt moved its
// base port (48989 before, 8335 now), or picked another because that one
// was busy (8435, 8535...), or the machine has a new address. When the
// paired Sunshine does not answer, the launcher searches the network, and
// this decides whether a reply is the paired StrmQt somewhere else.
//
// The paired StrmQt is the one announcing the Web Remote certificate pinned
// at pairing. A reply is unauthenticated, so this only says where to look:
// the stream still starts only from the Sunshine StrmQt vouched for, checked
// against the certificate Moonlight pinned.
namespace HostMove {

// The reply to follow; a null host when nothing moved or no reply is the
// paired StrmQt with a Sunshine.
DiscoveredHost follow(const QString& storedAddress, int storedSunshinePort, const QString& certFingerprint,
                      const QList<DiscoveredHost>& replies);

}

}
