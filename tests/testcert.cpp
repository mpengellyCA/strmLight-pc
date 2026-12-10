#include "testcert.h"

#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>

namespace {

QByteArray bioBytes(BIO* bio)
{
    char* data = nullptr;
    long length = BIO_get_mem_data(bio, &data);
    return QByteArray(data, int(length));
}

}

TestIdentity TestIdentity::make(const QString& commonName)
{
    TestIdentity identity;
    EVP_PKEY* key = EVP_EC_gen("P-256");
    X509* cert = X509_new();
    X509_set_version(cert, 2);
    static long serial = 1;
    ASN1_INTEGER_set(X509_get_serialNumber(cert), serial++);
    X509_gmtime_adj(X509_getm_notBefore(cert), -60);
    X509_gmtime_adj(X509_getm_notAfter(cert), 86400);
    X509_set_pubkey(cert, key);
    // OpenSSL 4 hands back a const subject name, so build our own and set
    // it as both subject and issuer (self-signed).
    X509_NAME* name = X509_NAME_new();
    QByteArray cn = commonName.toUtf8();
    X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_UTF8, reinterpret_cast<const unsigned char*>(cn.constData()),
                               -1, -1, 0);
    X509_set_subject_name(cert, name);
    X509_set_issuer_name(cert, name);
    X509_NAME_free(name);
    X509_sign(cert, key, EVP_sha256());

    BIO* certBio = BIO_new(BIO_s_mem());
    PEM_write_bio_X509(certBio, cert);
    identity.cert = QSslCertificate(bioBytes(certBio), QSsl::Pem);
    BIO_free(certBio);

    BIO* keyBio = BIO_new(BIO_s_mem());
    PEM_write_bio_PrivateKey(keyBio, key, nullptr, nullptr, 0, nullptr, nullptr);
    identity.key = QSslKey(bioBytes(keyBio), QSsl::Ec, QSsl::Pem);
    BIO_free(keyBio);

    X509_free(cert);
    EVP_PKEY_free(key);
    return identity;
}
