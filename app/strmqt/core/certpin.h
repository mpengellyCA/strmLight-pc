#pragma once

#include <QSslCertificate>
#include <QString>

namespace StrmQt {

// Trust on first use for StrmQt's self-signed certificate: its SHA-256 is
// recorded at pairing, and afterwards only that certificate is accepted. Its
// name is not checked: the certificate lists the addresses the host had when
// it was made, and the pin identifies it exactly.
namespace CertPin {

// Lowercase hex SHA-256 of the certificate's DER encoding; empty for a null one.
QString fingerprint(const QSslCertificate& cert);

// AA:BB:CC:... as StrmQt shows it under Settings, Web Remote.
QString display(const QString& fingerprint);

// "AA:BB:..." or "aabb..." to lowercase hex without separators; empty when
// it is not a SHA-256.
QString normalize(const QString& text);

// Whether both name the same certificate. Nothing matches a missing one.
bool matches(const QString& a, const QString& b);

// Connects once to read the certificate the server presents, for pairing.
// The handshake is abandoned as soon as the certificate is seen, so nothing
// is ever sent on this connection; the caller pins what it returns and talks
// to the server only through the pin. Blocks; empty when nothing answered.
QString fetch(const QString& host, quint16 port, int timeoutMs);

}

}
