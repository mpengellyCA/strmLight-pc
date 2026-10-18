#pragma once

#include <QByteArray>
#include <QHostAddress>
#include <QList>
#include <QString>

namespace StrmQt {

// One StrmQt host, as its discovery reply described it.
struct DiscoveredHost
{
    // The reply's source address: where the host is.
    QString address;
    QString name;
    int remotePort = 0;
    // The base port of the host's Sunshine; 0 when the reply named none, and
    // it cannot stream.
    int sunshinePort = 0;
    // The Web Remote certificate's SHA-256 as lowercase hex; empty when the
    // reply had none.
    QString fingerprint;
    // The UDP port of the host's clock (TimeService); 0 when the reply had none.
    int timePort = 0;

    bool canStream() const { return sunshinePort > 0; }
    bool isNull() const { return address.isEmpty(); }
    QString toString() const;
};

// Finds headless StrmQt hosts on the local network with StrmQt's own UDP
// broadcast: the datagram "STRMQT-DISCOVER 1" goes to port 8338 on
// 255.255.255.255 and on every IPv4 interface's own broadcast address, and a
// host answers by unicast with a JSON object naming itself and its ports
// (DiscoveryResponder in the StrmQt source).
//
// Moonlight's mDNS cannot do this job: the host may have mDNS turned off,
// and the StrmQt host's Sunshine shares its machine with another Sunshine.
//
// What a reply says is a hint for the user to pick from. The Web Remote's
// certificate is still pinned on first use, and the pairing code is what
// authenticates either side.
namespace Discovery {

constexpr quint16 kPort = 8338;
constexpr const char* kProbe = "STRMQT-DISCOVER 1";
constexpr int kDefaultRemotePort = 8338;
constexpr int kDefaultSunshinePort = 8335;

constexpr int kSends = 3;
constexpr int kSendIntervalMs = 500;
constexpr int kCollectMs = 2000;

// Reads one reply. Unknown fields are ignored; missing or unusable ports
// fall back to the default (the Web Remote) or to none (Sunshine). A null
// host when this is not a StrmQt reply.
DiscoveredHost parseReply(const QByteArray& data, const QString& address);

// Adds `host` to `hosts`, replacing an earlier reply from the same address.
void merge(QList<DiscoveredHost>& hosts, const DiscoveredHost& host);

// 255.255.255.255 and the broadcast address of every IPv4 interface that is up.
QList<QHostAddress> broadcastTargets();

// Sends the probe `sends` times, `intervalMs` apart, to each target, and
// collects replies until `collectMs` after the first send. Blocks; call it
// off the main thread. `ok` is false when no socket could be opened.
QList<DiscoveredHost> scan(const QList<QHostAddress>& targets, quint16 port, int sends, int intervalMs,
                           int collectMs, bool* ok = nullptr);

// The scan StrmLight runs: every broadcast target, port 8338, three sends
// 500 ms apart, replies for 2 s.
QList<DiscoveredHost> scan(bool* ok = nullptr);

}

}
