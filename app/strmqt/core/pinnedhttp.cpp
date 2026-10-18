#include "pinnedhttp.h"
#include "certpin.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QSslConfiguration>
#include <QSslSocket>

namespace StrmQt {

namespace {

qint64 nowMs()
{
    static QElapsedTimer timer = []() { QElapsedTimer t; t.start(); return t; }();
    return timer.elapsed();
}

int remaining(qint64 deadlineMs)
{
    qint64 left = deadlineMs - nowMs();
    return left > 0 ? int(left) : 0;
}

QByteArray hostHeader(const QString& host, quint16 port)
{
    QString name = host.contains(QLatin1Char(':')) && !host.startsWith(QLatin1Char('['))
            ? QLatin1Char('[') + host + QLatin1Char(']') : host;
    return (name + QLatin1Char(':') + QString::number(port)).toUtf8();
}

constexpr int kMaxHeaderBytes = 16 * 1024;
constexpr int kMaxBodyBytes = 1024 * 1024;

}

PinnedHttp::PinnedHttp(QString host, quint16 port, QString fingerprint)
    : m_Host(std::move(host)),
      m_Port(port),
      m_Fingerprint(CertPin::normalize(fingerprint))
{
}

PinnedHttp::~PinnedHttp()
{
    close();
}

QString PinnedHttp::baseUrl() const
{
    return QStringLiteral("https://") + QString::fromUtf8(hostHeader(m_Host, m_Port));
}

void PinnedHttp::close()
{
    if (m_Socket) {
        m_Socket->abort();
        m_Socket.reset();
    }
}

HttpResponse PinnedHttp::get(const QByteArray& path, const HttpHeaders& headers, int timeoutMs)
{
    return request("GET", path, headers, QByteArray(), timeoutMs);
}

HttpResponse PinnedHttp::postJson(const QByteArray& path, const QByteArray& json, const HttpHeaders& headers,
                                  int timeoutMs)
{
    HttpHeaders all = headers;
    all.append(qMakePair(QByteArray("Content-Type"), QByteArray("application/json")));
    return request("POST", path, all, json, timeoutMs);
}

HttpResponse::Error PinnedHttp::connectPinned(qint64 deadlineMs, QString* message)
{
    close();
    if (m_Fingerprint.isEmpty()) {
        *message = QStringLiteral("No certificate is pinned");
        return HttpResponse::CertMismatch;
    }

    m_Socket = std::make_unique<QSslSocket>();
    QSslSocket* socket = m_Socket.get();
    bool mismatch = false;
    const QString pin = m_Fingerprint;

    QSslConfiguration config = QSslConfiguration::defaultConfiguration();
    config.setPeerVerifyMode(QSslSocket::VerifyPeer);
    config.setProtocol(QSsl::TlsV1_2OrLater);
    socket->setSslConfiguration(config);

    // The pin is the trust: a self-signed certificate's errors are ignored
    // only for the exact certificate pinned at pairing, and only for this
    // handshake. Anything else fails the handshake before a byte is written.
    QObject::connect(socket, &QSslSocket::sslErrors, socket, [socket, pin, &mismatch](const QList<QSslError>& errors) {
        if (CertPin::fingerprint(socket->peerCertificate()) == pin) {
            socket->ignoreSslErrors(errors);
        }
        else {
            mismatch = true;
        }
    }, Qt::DirectConnection);

    socket->connectToHostEncrypted(m_Host, m_Port);
    if (!socket->waitForEncrypted(remaining(deadlineMs))) {
        HttpResponse::Error error = HttpResponse::NetworkError;
        if (mismatch) {
            error = HttpResponse::CertMismatch;
            *message = QStringLiteral("StrmQt's certificate is not the one that was paired");
        }
        else if (remaining(deadlineMs) == 0) {
            error = HttpResponse::TimedOut;
            *message = QStringLiteral("Timed out connecting");
        }
        else {
            *message = socket->errorString();
        }
        close();
        return error;
    }

    // A certificate the system trusts raises no errors; it is still the pin
    // that decides.
    if (CertPin::fingerprint(socket->peerCertificate()) != pin) {
        *message = QStringLiteral("StrmQt's certificate is not the one that was paired");
        close();
        return HttpResponse::CertMismatch;
    }
    return HttpResponse::NoError;
}

HttpResponse PinnedHttp::request(const QByteArray& method, const QByteArray& path, const HttpHeaders& headers,
                                 const QByteArray& body, int timeoutMs)
{
    qint64 deadline = nowMs() + timeoutMs;

    QByteArray wire = method + ' ' + path + " HTTP/1.1\r\n";
    wire += "Host: " + hostHeader(m_Host, m_Port) + "\r\n";
    wire += "Connection: keep-alive\r\n";
    wire += "Accept: application/json\r\n";
    for (const auto& header : headers) {
        wire += header.first + ": " + header.second + "\r\n";
    }
    if (method != "GET" || !body.isEmpty()) {
        wire += "Content-Length: " + QByteArray::number(body.size()) + "\r\n";
    }
    wire += "\r\n";
    wire += body;

    // A kept-alive connection StrmQt has closed meanwhile fails before any
    // answer arrives; that one is tried again once on a fresh connection.
    bool reused = m_Socket && m_Socket->state() == QAbstractSocket::ConnectedState && m_Socket->isEncrypted();
    for (int attempt = 0; attempt < 2; attempt++) {
        if (!reused) {
            QString message;
            HttpResponse::Error error = connectPinned(deadline, &message);
            if (error != HttpResponse::NoError) {
                HttpResponse failed;
                failed.error = error;
                failed.message = message;
                return failed;
            }
        }
        bool nothingRead = false;
        HttpResponse response = exchange(wire, deadline, &nothingRead);
        if (response.ok() || !reused || !nothingRead || remaining(deadline) == 0) {
            return response;
        }
        reused = false;
    }
    HttpResponse failed;
    failed.message = QStringLiteral("Connection lost");
    return failed;
}

HttpResponse PinnedHttp::exchange(const QByteArray& wire, qint64 deadlineMs, bool* nothingRead)
{
    HttpResponse response;
    QSslSocket* socket = m_Socket.get();
    *nothingRead = true;

    auto fail = [this, &response](HttpResponse::Error error, const QString& message) {
        response.error = error;
        response.message = message;
        close();
        return response;
    };

    socket->write(wire);
    while (socket->bytesToWrite() > 0) {
        if (!socket->waitForBytesWritten(remaining(deadlineMs))) {
            return fail(remaining(deadlineMs) == 0 ? HttpResponse::TimedOut : HttpResponse::NetworkError,
                        socket->errorString());
        }
    }

    QByteArray buffer;
    int headerEnd = -1;
    while ((headerEnd = buffer.indexOf("\r\n\r\n")) < 0) {
        if (buffer.size() > kMaxHeaderBytes) {
            return fail(HttpResponse::NetworkError, QStringLiteral("Answer headers too large"));
        }
        if (socket->bytesAvailable() == 0 && !socket->waitForReadyRead(remaining(deadlineMs))) {
            return fail(remaining(deadlineMs) == 0 ? HttpResponse::TimedOut : HttpResponse::NetworkError,
                        socket->errorString());
        }
        QByteArray chunk = socket->readAll();
        if (!chunk.isEmpty()) {
            *nothingRead = false;
        }
        buffer += chunk;
    }

    QList<QByteArray> lines = buffer.left(headerEnd).split('\n');
    QByteArray statusLine = lines.isEmpty() ? QByteArray() : lines.first().trimmed();
    QList<QByteArray> statusParts = statusLine.split(' ');
    bool statusOk = false;
    if (statusParts.size() >= 2 && statusParts[0].startsWith("HTTP/1.")) {
        response.status = statusParts[1].toInt(&statusOk);
    }
    if (!statusOk) {
        return fail(HttpResponse::NetworkError, QStringLiteral("Not an HTTP answer"));
    }

    qint64 length = -1;
    bool closeAfter = statusParts[0] == "HTTP/1.0";
    for (int i = 1; i < lines.size(); i++) {
        QByteArray line = lines[i].trimmed();
        int colon = line.indexOf(':');
        if (colon <= 0) {
            continue;
        }
        QByteArray name = line.left(colon).trimmed().toLower();
        QByteArray value = line.mid(colon + 1).trimmed();
        if (name == "content-length") {
            bool ok = false;
            length = value.toLongLong(&ok);
            if (!ok || length < 0 || length > kMaxBodyBytes) {
                return fail(HttpResponse::NetworkError, QStringLiteral("Bad Content-Length"));
            }
        }
        else if (name == "connection") {
            closeAfter = value.toLower() == "close" ? true : closeAfter;
        }
        else if (name == "transfer-encoding") {
            return fail(HttpResponse::NetworkError, QStringLiteral("Unexpected Transfer-Encoding"));
        }
    }

    QByteArray body = buffer.mid(headerEnd + 4);
    if (length < 0) {
        // No framing: the body runs to the end of the connection.
        while (socket->waitForReadyRead(remaining(deadlineMs))) {
            body += socket->readAll();
            if (body.size() > kMaxBodyBytes) {
                return fail(HttpResponse::NetworkError, QStringLiteral("Answer too large"));
            }
        }
        body += socket->readAll();
        closeAfter = true;
    }
    else {
        while (body.size() < length) {
            if (socket->bytesAvailable() == 0 && !socket->waitForReadyRead(remaining(deadlineMs))) {
                return fail(remaining(deadlineMs) == 0 ? HttpResponse::TimedOut : HttpResponse::NetworkError,
                            QStringLiteral("Answer cut short"));
            }
            body += socket->readAll();
        }
        body.truncate(length);
    }

    response.body = body;
    response.error = HttpResponse::NoError;
    if (closeAfter) {
        close();
    }
    return response;
}

}
