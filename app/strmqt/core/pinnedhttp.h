#pragma once

#include <QByteArray>
#include <QList>
#include <QPair>
#include <QString>

#include <memory>

class QSslSocket;

namespace StrmQt {

struct HttpResponse
{
    enum Error {
        NoError,
        // Could not connect, the connection dropped, or the answer was cut short.
        NetworkError,
        TimedOut,
        // The server presented a certificate other than the pinned one.
        // Nothing was sent.
        CertMismatch,
    };

    Error error = NetworkError;
    int status = 0;
    QByteArray body;
    QString message;

    bool ok() const { return error == NoError; }
};

using HttpHeaders = QList<QPair<QByteArray, QByteArray>>;

// HTTPS/1.1 to one StrmQt Web Remote, pinned to its certificate's SHA-256,
// over one kept-alive connection, with blocking calls. It is used from one
// thread only (a SerialExecutor's), which also destroys it.
//
// StrmQt frames every answer with Content-Length (WebRemoteServer's
// sendResponse), so that is all this reads.
//
// A pinned certificate is checked at every handshake, before anything is
// written: TLS errors are ignored only when the certificate presented is
// exactly the pinned one (which is how a self-signed certificate is
// trusted), and a certificate the system trusts is still compared with the
// pin.
class PinnedHttp
{
public:
    PinnedHttp(QString host, quint16 port, QString fingerprint);
    ~PinnedHttp();

    PinnedHttp(const PinnedHttp&) = delete;
    PinnedHttp& operator=(const PinnedHttp&) = delete;

    HttpResponse get(const QByteArray& path, const HttpHeaders& headers, int timeoutMs = 3000);

    // A JSON body, sent with Content-Type: application/json (StrmQt answers
    // 415 to anything else).
    HttpResponse postJson(const QByteArray& path, const QByteArray& json, const HttpHeaders& headers,
                          int timeoutMs = 3000);

    // Drops the connection; the next request opens a new one.
    void close();

    QString baseUrl() const;

private:
    HttpResponse request(const QByteArray& method, const QByteArray& path, const HttpHeaders& headers,
                         const QByteArray& body, int timeoutMs);
    HttpResponse exchange(const QByteArray& wire, qint64 deadlineMs, bool* nothingRead);
    HttpResponse::Error connectPinned(qint64 deadlineMs, QString* message);

    QString m_Host;
    quint16 m_Port;
    QString m_Fingerprint;
    std::unique_ptr<QSslSocket> m_Socket;
};

}
