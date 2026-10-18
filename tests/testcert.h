#pragma once

#include <QSslCertificate>
#include <QSslKey>

// A self-signed certificate and its key, made with OpenSSL, as StrmQt makes its own.
struct TestIdentity
{
    QSslCertificate cert;
    QSslKey key;

    static TestIdentity make(const QString& commonName = QStringLiteral("StrmQt"));
};
