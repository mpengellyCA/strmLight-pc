#include "fakestrmqt.h"
#include "json.h"

#include <QJsonObject>
#include <QUdpSocket>

#include "monotonic.h"
#include "timepacket.h"

#include <QSslSocket>
#include <QTcpServer>
#include <QThread>
#include <QUuid>

#include <condition_variable>

const QByteArray FakeStrmQt::kStream =
        "{\"width\":3840,\"height\":2160,\"fps\":30,\"bitrateKbps\":40000,\"codec\":\"auto\",\"audio\":\"2\"}";

const QSet<QString>& FakeStrmQt::knownActions()
{
    static const QSet<QString> actions{
        "nav.up", "nav.down", "nav.left", "nav.right", "nav.select", "nav.back", "app.toggleMenu",
        "nav.contextMenu", "player.togglePause", "player.seekBackward", "player.seekBackwardLong",
        "player.seekForward", "player.seekForwardLong", "player.stop", "player.next", "player.previous",
        "player.volumeUp", "player.volumeDown",
    };
    return actions;
}

namespace {

class DescriptorServer : public QTcpServer
{
public:
    QList<qintptr> pending;

protected:
    void incomingConnection(qintptr descriptor) override
    {
        pending.append(descriptor);
    }
};

}

FakeStrmQt::FakeStrmQt(const TestIdentity& identity, quint16 port, Tokens tokens)
    : m_Identity(identity),
      m_Tokens(tokens ? tokens : std::make_shared<std::pair<std::mutex, QSet<QString>>>()),
      m_Stream(kStream)
{
    std::mutex readyMutex;
    std::condition_variable ready;
    bool listening = false;
    m_Accept = std::thread([this, port, &readyMutex, &ready, &listening]() {
        DescriptorServer server;
        bool ok = server.listen(QHostAddress::LocalHost, port);
        {
            std::lock_guard<std::mutex> lock(readyMutex);
            m_Port = ok ? server.serverPort() : 0;
            listening = true;
        }
        ready.notify_all();
        if (!ok) {
            return;
        }
        while (!m_Stopped) {
            server.waitForNewConnection(20);
            while (!server.pending.isEmpty()) {
                qintptr descriptor = server.pending.takeFirst();
                m_Connections++;
                std::thread([this, descriptor]() {
                    serve(descriptor);
                    m_Connections--;
                }).detach();
            }
        }
        server.close();
    });
    std::unique_lock<std::mutex> lock(readyMutex);
    ready.wait(lock, [&listening]() { return listening; });
}

FakeStrmQt::~FakeStrmQt()
{
    stop();
}

void FakeStrmQt::stop()
{
    m_Stopped = true;
    if (m_Accept.joinable()) {
        m_Accept.join();
    }
    if (m_Time.joinable()) {
        m_Time.join();
    }
    // Connections notice within their poll interval.
    for (int i = 0; i < 300 && m_Connections > 0; i++) {
        QThread::msleep(10);
    }
}

void FakeStrmQt::typeCode(const QString& code)
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_TypedCode = code;
    m_CodeMisses = 0;
}

QString FakeStrmQt::typedCode()
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    return m_TypedCode;
}

QString FakeStrmQt::pairDevice()
{
    QString token = QUuid::createUuid().toString(QUuid::WithoutBraces);
    std::lock_guard<std::mutex> lock(m_Tokens->first);
    m_Tokens->second.insert(token);
    return token;
}

void FakeStrmQt::removeAllTokens()
{
    std::lock_guard<std::mutex> lock(m_Tokens->first);
    m_Tokens->second.clear();
}

void FakeStrmQt::setSunshineFingerprint(const QString& fingerprint)
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_SunshineFingerprint = fingerprint;
}

void FakeStrmQt::setStream(const QByteArray& stream)
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_Stream = stream;
}

QStringList FakeStrmQt::actions()
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    return m_Actions;
}

QStringList FakeStrmQt::pairNames()
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    return m_PairNames;
}

QStringList FakeStrmQt::pairBodies()
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    return m_PairBodies;
}

QStringList FakeStrmQt::syncBodies()
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    return m_SyncBodies;
}

void FakeStrmQt::serve(qintptr descriptor)
{
    QSslSocket socket;
    if (!socket.setSocketDescriptor(descriptor)) {
        return;
    }
    socket.setLocalCertificate(m_Identity.cert);
    socket.setPrivateKey(m_Identity.key);
    socket.setPeerVerifyMode(QSslSocket::VerifyNone);
    socket.startServerEncryption();
    while (!socket.isEncrypted()) {
        if (m_Stopped || socket.state() != QAbstractSocket::ConnectedState) {
            return;
        }
        socket.waitForEncrypted(20);
    }

    QByteArray buffer;
    while (!m_Stopped && socket.state() == QAbstractSocket::ConnectedState) {
        int headerEnd = buffer.indexOf("\r\n\r\n");
        if (headerEnd < 0) {
            if (socket.bytesAvailable() == 0) {
                socket.waitForReadyRead(20);
            }
            buffer += socket.readAll();
            continue;
        }
        Request request;
        QList<QByteArray> lines = buffer.left(headerEnd).split('\n');
        QList<QByteArray> requestLine = lines.first().trimmed().split(' ');
        if (requestLine.size() < 2) {
            return;
        }
        request.method = requestLine[0];
        request.path = requestLine[1];
        for (int i = 1; i < lines.size(); i++) {
            QByteArray line = lines[i].trimmed();
            int colon = line.indexOf(':');
            if (colon > 0) {
                request.headers.insert(line.left(colon).trimmed().toLower(), line.mid(colon + 1).trimmed());
            }
        }
        int length = request.headers.value("content-length", "0").toInt();
        while (buffer.size() < headerEnd + 4 + length) {
            if (m_Stopped || socket.state() != QAbstractSocket::ConnectedState) {
                return;
            }
            if (socket.bytesAvailable() == 0) {
                socket.waitForReadyRead(20);
            }
            buffer += socket.readAll();
        }
        request.body = buffer.mid(headerEnd + 4, length);
        buffer = buffer.mid(headerEnd + 4 + length);

        requests++;
        QPair<int, QByteArray> answer = route(request);
        QByteArray response = "HTTP/1.1 " + QByteArray::number(answer.first) + " X\r\n"
                + "Content-Type: application/json\r\n"
                + "Content-Length: " + QByteArray::number(answer.second.size()) + "\r\n\r\n" + answer.second;
        socket.write(response);
        while (socket.bytesToWrite() > 0 && socket.waitForBytesWritten(1000)) {
        }
    }
    socket.abort();
}

QPair<int, QByteArray> FakeStrmQt::route(const Request& request)
{
    if (request.path == "/api/auth/pin") {
        return authPin(request);
    }
    if (request.path == "/api/action") {
        return action(request);
    }
    if (request.path == "/api/strmlight/host" && !noVouching) {
        return host(request);
    }
    if (request.path == "/api/strmlight/sync" && !noSync) {
        return sync(request);
    }
    if (request.path == "/api/strmlight/settings" && !noSettings) {
        return settings(request);
    }
    if (request.path == "/api/strmlight/audio") {
        return audio(request);
    }
    return {404, "{\"error\":\"Unknown endpoint\"}"};
}

bool FakeStrmQt::authorized(const Request& request)
{
    QByteArray header = request.headers.value("authorization");
    if (!header.startsWith("Bearer ")) {
        return false;
    }
    std::lock_guard<std::mutex> lock(m_Tokens->first);
    return m_Tokens->second.contains(QString::fromUtf8(header.mid(7).trimmed()));
}

static bool isJson(const QMap<QByteArray, QByteArray>& headers)
{
    return headers.value("content-type").startsWith("application/json");
}

QByteArray FakeStrmQt::vouch()
{
    // Called with m_Mutex held.
    return m_SunshineFingerprint.isEmpty() || noVouching
            ? QByteArray() : ",\"sunshineFingerprint\":\"" + m_SunshineFingerprint.toUtf8() + "\"";
}

QPair<int, QByteArray> FakeStrmQt::authPin(const Request& request)
{
    bool isAuthorized = authorized(request);
    std::lock_guard<std::mutex> lock(m_Mutex);
    if (request.method == "GET") {
        QByteArray pairing = oldStrmQt ? QByteArray()
                : ",\"pairing\":\"" + QByteArray(m_TypedCode.isEmpty() ? "none" : "strmlight") + "\"";
        return {200, "{\"authorized\":" + QByteArray(!requirePin || isAuthorized ? "true" : "false") + pairing
                        + ",\"required\":" + (requirePin ? "true" : "false") + "}"};
    }
    if (!isJson(request.headers)) {
        return {415, "{\"error\":\"Expected application/json\"}"};
    }
    QString name = QString::fromUtf8(request.headers.value("x-strmlight")).trimmed();
    pairPosts++;
    m_PairBodies.append(QString::fromUtf8(request.body));
    m_PairNames.append(name);
    bool strmLight = !name.isEmpty();
    if (strmLight && m_TypedCode.isEmpty()) {
        // Nothing typed in yet: nothing to guess at, nothing counted.
        return {202, "{\"pending\":true}"};
    }
    if (lockedOut) {
        return {429, "{\"error\":\"Too many failed attempts. Please wait.\"}"};
    }
    if (!strmLight) {
        return {403, "{\"error\":\"No code is showing on the TV.\"}"};
    }
    if (request.body == "{\"pin\":\"" + m_TypedCode.toUtf8() + "\"}") {
        m_TypedCode.clear(); // one code, one device
        QString token = QUuid::createUuid().toString(QUuid::WithoutBraces);
        {
            std::lock_guard<std::mutex> tokens(m_Tokens->first);
            m_Tokens->second.insert(token);
        }
        return {200, "{\"token\":\"" + token.toUtf8() + "\"" + vouch() + "}"};
    }
    if (++m_CodeMisses >= kMaxCodeMisses) {
        m_TypedCode.clear();
    }
    return {403, "{\"error\":\"Invalid PIN\"}"};
}

QPair<int, QByteArray> FakeStrmQt::host(const Request& request)
{
    hostRequests++;
    if (request.method != "GET") {
        return {405, "{\"error\":\"Method not allowed\"}"};
    }
    if ((requirePin && !authorized(request)) || hostRefusesTokens) {
        return {401, "{\"error\":\"Unauthorized\"}"};
    }
    std::lock_guard<std::mutex> lock(m_Mutex);
    return {200, "{\"name\":\"StrmQt\"" + vouch() + (m_Stream.isEmpty() ? QByteArray() : ",\"stream\":" + m_Stream)
                    + ",\"timePort\":8339}"};
}

QPair<int, QByteArray> FakeStrmQt::action(const Request& request)
{
    actionPosts++;
    if (!isJson(request.headers)) {
        return {415, "{\"error\":\"Expected application/json\"}"};
    }
    if (requirePin && !authorized(request)) {
        return {401, "{\"error\":\"Unauthorized\",\"requirePin\":true}"};
    }
    QByteArray body = request.body;
    QString id;
    if (body.startsWith("{\"action\":\"") && body.endsWith("\"}")) {
        id = QString::fromUtf8(body.mid(11, body.size() - 13));
    }
    if (!knownActions().contains(id)) {
        return {400, "{\"error\":\"Unknown action\"}"};
    }
    if (actionDelayMs > 0) {
        QThread::msleep(actionDelayMs);
    }
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_Actions.append(id);
    return {200, "{\"ok\":true}"};
}

QPair<int, QByteArray> FakeStrmQt::sync(const Request& request)
{
    syncPosts++;
    if (request.method != "POST") {
        return {405, "{\"error\":\"Method not allowed\"}"};
    }
    if (!isJson(request.headers)) {
        return {415, "{\"error\":\"Expected application/json\"}"};
    }
    if (requirePin && !authorized(request)) {
        return {401, "{\"error\":\"Unauthorized\"}"};
    }
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_SyncBodies.append(QString::fromUtf8(request.body));
    if (syncFails) {
        return {500, "{}"};
    }
    if (!m_SyncAnswer.isEmpty()) {
        return {200, m_SyncAnswer};
    }
    return {200, "{\"delayMs\":" + QByteArray::number(syncDelayMs.load()) + ",\"tvs\":2}"};
}

QByteArray FakeStrmQt::settingsJson()
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    QByteArray offsets;
    for (auto it = m_SettingsOffsets.constBegin(); it != m_SettingsOffsets.constEnd(); ++it) {
        offsets += (offsets.isEmpty() ? "" : ",") + StrmQt::Json::quote(it.key()) + ":" + QByteArray::number(it.value());
    }
    QByteArray more;
    if (m_SettingsFormats) {
        QByteArray list;
        for (const QString& f : *m_SettingsFormats) {
            list += (list.isEmpty() ? "" : ",") + StrmQt::Json::quote(f);
        }
        more += ",\"formats\":[" + list + "]";
    }
    if (!m_SettingsCalibrated.isEmpty()) {
        more += ",\"calibrated\":" + m_SettingsCalibrated;
    }
    return QByteArray("{\"synced\":") + (settingsSynced ? "true" : "false") + ",\"offsets\":{" + offsets
           + "},\"migrated\":" + (settingsMigrated ? "true" : "false") + ",\"format\":"
           + StrmQt::Json::quote(m_SettingsFormat) + more + "}";
}

QPair<int, QByteArray> FakeStrmQt::settings(const Request& request)
{
    if (request.method == "POST" && !isJson(request.headers)) {
        return {415, "{\"error\":\"Expected application/json\"}"};
    }
    if (requirePin && !authorized(request)) {
        return {401, "{\"error\":\"Unauthorized\"}"};
    }
    if (request.method == "POST") {
        QJsonObject body;
        bool parsed = StrmQt::Json::parseObject(request.body, &body);
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_SettingsPosts.append(QString::fromUtf8(request.body));
            if (settingsFails) {
                return {500, "{}"};
            }
            if (parsed) {
                if (body.value("format").isString()) {
                    m_SettingsFormat = body.value("format").toString();
                }
                if (body.value("synced").isBool()) {
                    settingsSynced = body.value("synced").toBool();
                }
                QString route = body.value("route").toString();
                if (!route.isEmpty() && body.value("offsetMs").isDouble()) {
                    m_SettingsOffsets[route] = int(body.value("offsetMs").toDouble());
                }
                if (!route.isEmpty() && body.value("migrateOffsetMs").isDouble() && !settingsMigrated) {
                    m_SettingsOffsets[route] = int(body.value("migrateOffsetMs").toDouble());
                    settingsMigrated = true;
                }
            }
        }
    } else if (request.method != "GET") {
        return {405, "{\"error\":\"Method not allowed\"}"};
    }
    return {200, settingsJson()};
}

void FakeStrmQt::setSyncAnswer(const QByteArray& answer)
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_SyncAnswer = answer;
}

void FakeStrmQt::setSettingsFormat(const QString& format)
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_SettingsFormat = format;
}

QString FakeStrmQt::settingsFormat()
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    return m_SettingsFormat;
}

void FakeStrmQt::setSettingsFormats(std::optional<QStringList> formats)
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_SettingsFormats = std::move(formats);
}

void FakeStrmQt::setSettingsOffset(const QString& route, int ms)
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_SettingsOffsets[route] = ms;
}

void FakeStrmQt::setSettingsCalibrated(const QByteArray& json)
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_SettingsCalibrated = json;
}

QStringList FakeStrmQt::settingsPosts()
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    return m_SettingsPosts;
}

quint16 FakeStrmQt::startTimeService(qint64 offsetNs)
{
    std::mutex readyMutex;
    std::condition_variable ready;
    bool started = false;
    quint16 port = 0;
    m_Time = std::thread([this, offsetNs, &readyMutex, &ready, &started, &port]() {
        QUdpSocket socket;
        bool ok = socket.bind(QHostAddress::LocalHost, 0);
        {
            std::lock_guard<std::mutex> lock(readyMutex);
            port = ok ? socket.localPort() : 0;
            started = true;
        }
        ready.notify_all();
        while (ok && !m_Stopped) {
            if (!socket.waitForReadyRead(20)) {
                continue;
            }
            while (socket.hasPendingDatagrams()) {
                QByteArray data(int(socket.pendingDatagramSize()), '\0');
                QHostAddress sender;
                quint16 senderPort = 0;
                socket.readDatagram(data.data(), data.size(), &sender, &senderPort);
                qint64 t2 = StrmQt::nowNs() + offsetNs;
                auto request = StrmQt::TimePacket::parse(data);
                if (request && !request->isReply) {
                    socket.writeDatagram(StrmQt::TimePacket::reply(*request, t2, StrmQt::nowNs() + offsetNs, 4242),
                                         sender, senderPort);
                }
            }
        }
    });
    std::unique_lock<std::mutex> lock(readyMutex);
    ready.wait(lock, [&]() { return started; });
    return port;
}

void FakeStrmQt::setAudioAnswer(const QByteArray& answer)
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_AudioAnswer = answer;
}

void FakeStrmQt::setAudioHost(std::function<QByteArray()> answerer)
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_AudioHost = std::move(answerer);
}

QStringList FakeStrmQt::audioBodies()
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    return m_AudioBodies;
}

QPair<int, QByteArray> FakeStrmQt::audio(const Request& request)
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    if (request.method == "POST") {
        // Every subscribe is counted, a 404's too: a player's retries are seen.
        m_AudioBodies.append(QString::fromUtf8(request.body));
    }
    if (m_AudioAnswer.isEmpty() && !m_AudioHost) {
        // The host's sound is off: the path falls through, as on the real host.
        return {404, "{\"error\":\"Unknown endpoint\"}"};
    }
    if (request.method != "POST") {
        return {405, "{\"error\":\"Method not allowed\"}"};
    }
    if (!isJson(request.headers)) {
        return {415, "{\"error\":\"Expected application/json\"}"};
    }
    if (requirePin && !authorized(request)) {
        return {401, "{\"error\":\"Unauthorized\"}"};
    }
    return {200, m_AudioAnswer.isEmpty() ? m_AudioHost() : m_AudioAnswer};
}
