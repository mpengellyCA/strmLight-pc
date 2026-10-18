#include "certpin.h"

#include <QCryptographicHash>
#include <QSslSocket>

namespace StrmQt {
namespace CertPin {

QString fingerprint(const QSslCertificate& cert)
{
    if (cert.isNull()) {
        return QString();
    }
    return QString::fromLatin1(cert.digest(QCryptographicHash::Sha256).toHex());
}

QString display(const QString& fingerprint)
{
    QString out;
    for (int i = 0; i < fingerprint.size(); i += 2) {
        if (i > 0) {
            out += QLatin1Char(':');
        }
        out += fingerprint.mid(i, 2);
    }
    return out.toUpper();
}

QString normalize(const QString& text)
{
    QString hex;
    hex.reserve(64);
    for (QChar c : text) {
        if (c == QLatin1Char(':') || c == QLatin1Char(' ')) {
            continue;
        }
        char l = c.toLatin1();
        bool isHex = (l >= '0' && l <= '9') || (l >= 'a' && l <= 'f') || (l >= 'A' && l <= 'F');
        if (!isHex) {
            return QString();
        }
        hex += c.toLower();
    }
    return hex.size() == 64 ? hex : QString();
}

bool matches(const QString& a, const QString& b)
{
    QString na = normalize(a);
    return !na.isEmpty() && na == normalize(b);
}

QString fetch(const QString& host, quint16 port, int timeoutMs)
{
    QSslSocket socket;
    QSslCertificate seen;
    // The certificate is read where the handshake reports it. No error is
    // ignored, so the handshake then fails and nothing is ever sent.
    QObject::connect(&socket, &QSslSocket::sslErrors, &socket, [&socket, &seen](const QList<QSslError>&) {
        seen = socket.peerCertificate();
    }, Qt::DirectConnection);
    socket.setPeerVerifyMode(QSslSocket::VerifyPeer);
    socket.connectToHostEncrypted(host, port);
    if (socket.waitForEncrypted(timeoutMs) && seen.isNull()) {
        // A certificate the system already trusts raises no errors.
        seen = socket.peerCertificate();
    }
    socket.abort();
    return fingerprint(seen);
}

}
}
