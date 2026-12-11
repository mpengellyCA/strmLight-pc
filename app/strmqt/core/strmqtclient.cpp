#include "strmqtclient.h"
#include "certpin.h"
#include "json.h"
#include "pinnedhttp.h"

#include <QJsonObject>
#include <QLocale>
#include <QtDebug>

#include <mutex>

namespace StrmQt {

using namespace std::chrono;

QString Vouch::toString() const
{
    static const char* const kinds[] = {"VOUCHED", "NONE", "UNPAIRED", "UNREACHABLE", "CERT_CHANGED"};
    QString out = QString::fromLatin1(kinds[kind]);
    if (!fingerprint.isEmpty()) {
        out += QLatin1Char(' ') + fingerprint;
    }
    if (stream) {
        out += QStringLiteral(", stream ") + stream->toString();
    }
    return out;
}

namespace {

// What GET /api/auth/pin says about this device.
enum class Auth { Open, Authorized, NeedsPairing, OldStrmQt, Failed };

}

struct StrmQtClient::Impl : std::enable_shared_from_this<Impl>
{
    Impl(QString host, int port, QString fingerprint, QString token, StateListener listener)
        : executor("StrmQt remote"),
          http(std::make_unique<PinnedHttp>(host, quint16(port), fingerprint)),
          listener(std::move(listener)),
          token(std::move(token))
    {
    }

    SerialExecutor executor;
    // Created here, used and destroyed on the executor's thread only.
    std::unique_ptr<PinnedHttp> http;
    StateListener listener;
    std::atomic<int> pending{0};

    int pairPollMs = kPairPollMs;
    int pairLockoutMs = kPairLockoutMs;

    // Everything below is touched on the executor thread only.
    QString token;
    State state = State::Connecting;
    SerialExecutor::TaskId keepAlive = 0;
    bool stopped = false;
    // Whatever was queued before the last failure is stale and is dropped.
    bool hasFailed = false;
    Clock::time_point failedAt;
    std::optional<Pairing> pairingStatus;

    HttpHeaders authHeaders() const
    {
        HttpHeaders headers;
        if (!token.isEmpty()) {
            headers.append(qMakePair(QByteArray("Authorization"), QByteArray("Bearer " + token.toUtf8())));
        }
        return headers;
    }

    void submit(SerialExecutor::Task task) { executor.post(std::move(task)); }

    void setState(State next)
    {
        if (next != state) {
            state = next;
            if (listener && !stopped) {
                listener(next);
            }
        }
    }

    void unpaired()
    {
        token.clear();
        setState(State::Unpaired);
    }

    void failed(const HttpResponse& response)
    {
        hasFailed = true;
        failedAt = Clock::now();
        http->close();
        if (response.error == HttpResponse::CertMismatch) {
            setState(State::CertChanged);
        }
        else {
            qWarning() << "StrmQt remote:" << response.message;
            setState(State::Down);
        }
    }

    // Probes GET /api/auth/pin. `failure` is set when it did not answer.
    Auth probe(HttpResponse* failure)
    {
        HttpResponse response = http->get("/api/auth/pin", authHeaders());
        if (!response.ok() || response.status != 200) {
            if (response.ok()) {
                response.error = HttpResponse::NetworkError;
                response.message = QStringLiteral("Unexpected answer %1").arg(response.status);
            }
            *failure = response;
            return Auth::Failed;
        }
        QJsonObject answer;
        Json::parseObject(response.body, &answer);
        if (!answer.value(QLatin1String("required")).toBool(false)) {
            return Auth::Open;
        }
        if (!token.isEmpty() && answer.value(QLatin1String("authorized")).toBool(false)) {
            return Auth::Authorized;
        }
        return answer.contains(QLatin1String("pairing")) ? Auth::NeedsPairing : Auth::OldStrmQt;
    }

    void keepAliveTick()
    {
        if (stopped || state == State::Unpaired) {
            return;
        }
        HttpResponse failure;
        Auth auth = probe(&failure);
        if (auth == Auth::Failed) {
            failed(failure);
        }
        else if (auth == Auth::Open || auth == Auth::Authorized) {
            setState(State::Up);
        }
        else {
            unpaired();
        }
        scheduleKeepAlive();
    }

    void scheduleKeepAlive()
    {
        if (stopped || state == State::Unpaired) {
            return;
        }
        executor.cancel(keepAlive);
        int delay = state == State::Up ? kKeepAliveMs : kRetryWhenDownMs;
        std::weak_ptr<Impl> weak = weak_from_this();
        keepAlive = executor.schedule(milliseconds(delay), [weak]() {
            if (auto self = weak.lock()) {
                self->keepAliveTick();
            }
        });
    }

    void doAction(const QString& action)
    {
        HttpResponse response = http->postJson("/api/action", "{\"action\":" + Json::quote(action) + "}",
                                               authHeaders());
        if (!response.ok()) {
            failed(response);
        }
        else if (response.status == 200) {
            setState(State::Up);
        }
        else if (response.status == 400) {
            // The channel is fine; this StrmQt has no such action.
            qWarning() << "StrmQt does not know the action" << action;
            setState(State::Up);
        }
        else if (response.status == 401) {
            // Tokens outlive StrmQt's restarts: this device was removed.
            unpaired();
        }
        else {
            qWarning() << "StrmQt answered" << response.status << "to" << action;
        }
        scheduleKeepAlive();
    }

    void setPairing(const PairingListener& listener, Pairing next)
    {
        if (!pairingStatus || *pairingStatus != next) {
            pairingStatus = next;
            if (!stopped && listener.onPairing) {
                listener.onPairing(next);
            }
        }
    }

    void paired(const PairingListener& listener, const QString& newToken, const QString& sunshine)
    {
        token = newToken;
        setState(State::Up);
        if (!stopped && listener.onPaired) {
            listener.onPaired(newToken, sunshine);
        }
    }

    void pairTick(const QString& code, const QByteArray& header, const PairingListener& listener, bool probeFirst)
    {
        if (stopped) {
            return;
        }
        int next = pairPollMs;
        bool probeNext = false;
        HttpResponse failure;
        bool hasFailure = false;

        if (probeFirst) {
            Auth auth = probe(&failure);
            if (auth == Auth::Open || auth == Auth::Authorized) {
                paired(listener, auth == Auth::Open ? QString() : token, QString());
                return;
            }
            if (auth == Auth::OldStrmQt) {
                setPairing(listener, Pairing::Unsupported);
                return;
            }
            if (auth == Auth::Failed) {
                hasFailure = true;
            }
            else {
                token.clear();
            }
        }

        if (!hasFailure) {
            // The name may hold any character; StrmQt reads it as UTF-8.
            HttpResponse response = http->postJson("/api/auth/pin", "{\"pin\":" + Json::quote(code) + "}",
                                                   HttpHeaders{qMakePair(QByteArray("X-StrmLight"), header)});
            if (!response.ok()) {
                failure = response;
                hasFailure = true;
            }
            else {
                switch (response.status) {
                case 202:
                    setPairing(listener, Pairing::Waiting);
                    break;
                case 200: {
                    QJsonObject answer;
                    Json::parseObject(response.body, &answer);
                    QString newToken = answer.value(QLatin1String("token")).toString();
                    if (newToken.isEmpty()) {
                        failure.error = HttpResponse::NetworkError;
                        failure.message = QStringLiteral("No token in the pairing answer");
                        hasFailure = true;
                        break;
                    }
                    paired(listener, newToken, sunshineFingerprint(response.body));
                    return;
                }
                case 403:
                    setPairing(listener, Pairing::WrongCode);
                    break;
                case 429:
                    setPairing(listener, Pairing::LockedOut);
                    next = pairLockoutMs;
                    break;
                default:
                    failure.error = HttpResponse::NetworkError;
                    failure.message = QStringLiteral("Unexpected answer %1").arg(response.status);
                    hasFailure = true;
                    break;
                }
            }
        }

        if (hasFailure) {
            failed(failure);
            if (failure.error == HttpResponse::CertMismatch) {
                setPairing(listener, Pairing::CertChanged);
                return;
            }
            setPairing(listener, Pairing::Unreachable);
            // StrmQt may have come back with its settings changed.
            probeNext = true;
        }

        std::weak_ptr<Impl> weak = weak_from_this();
        executor.schedule(milliseconds(next), [weak, code, header, listener, probeNext]() {
            if (auto self = weak.lock()) {
                self->pairTick(code, header, listener, probeNext);
            }
        });
    }
};

StrmQtClient::StrmQtClient(QString host, int port, QString certFingerprint, QString token, StateListener listener)
    : m_Impl(std::make_shared<Impl>(std::move(host), port, std::move(certFingerprint), std::move(token),
                                    std::move(listener)))
{
}

StrmQtClient::~StrmQtClient()
{
    stop();
}

QString StrmQtClient::newPairingCode(std::mt19937& random)
{
    std::uniform_int_distribution<int> digits(0, 9999);
    return QStringLiteral("%1").arg(digits(random), 4, 10, QLatin1Char('0'));
}

QString StrmQtClient::newPairingCode()
{
    std::random_device device;
    std::mt19937 random(device());
    return newPairingCode(random);
}

QString StrmQtClient::deviceHeader(const QString& name)
{
    QString out;
    out.reserve(name.size());
    for (QChar c : name) {
        out += (c.category() == QChar::Other_Control || c.isSpace()) ? QLatin1Char(' ') : c;
    }
    QString tidy = out.simplified();
    if (tidy.size() > kMaxDeviceName) {
        int end = kMaxDeviceName;
        if (tidy.at(end - 1).isHighSurrogate()) {
            end--;
        }
        tidy = tidy.left(end).trimmed();
    }
    return tidy.isEmpty() ? QStringLiteral("StrmLight") : tidy;
}

void StrmQtClient::start()
{
    std::weak_ptr<Impl> weak = m_Impl;
    m_Impl->submit([weak]() {
        if (auto self = weak.lock()) {
            self->keepAliveTick();
        }
    });
}

void StrmQtClient::stop()
{
    std::shared_ptr<Impl> impl = m_Impl;
    // The last task holds the state, so the connection closes on its own thread.
    impl->submit([impl]() {
        impl->stopped = true;
        impl->executor.cancel(impl->keepAlive);
        impl->http.reset();
        impl->executor.shutdown();
    });
    impl->executor.shutdown();
}

int StrmQtClient::pending() const
{
    return m_Impl->pending.load();
}

void StrmQtClient::send(const QString& action, bool repeat)
{
    if (repeat && m_Impl->pending.load() > 0) {
        return;
    }
    Clock::time_point queuedAt = Clock::now();
    m_Impl->pending++;
    std::weak_ptr<Impl> weak = m_Impl;
    bool queued = m_Impl->executor.post([weak, action, queuedAt]() {
        auto self = weak.lock();
        if (!self) {
            return;
        }
        auto age = duration_cast<milliseconds>(Clock::now() - queuedAt).count();
        bool afterLastFailure = !self->hasFailed || queuedAt > self->failedAt;
        if (!self->stopped && self->state != State::Unpaired && afterLastFailure && age <= kMaxActionAgeMs) {
            self->doAction(action);
        }
        self->pending--;
    });
    if (!queued) {
        m_Impl->pending--;
    }
}

void StrmQtClient::startPairing(const QString& code, const QString& deviceName, PairingListener listener)
{
    QByteArray header = deviceHeader(deviceName).toUtf8();
    std::weak_ptr<Impl> weak = m_Impl;
    m_Impl->submit([weak, code, header, listener]() {
        if (auto self = weak.lock()) {
            self->pairTick(code, header, listener, true);
        }
    });
}

void StrmQtClient::setPairIntervals(int pollMs, int lockoutMs)
{
    m_Impl->pairPollMs = pollMs;
    m_Impl->pairLockoutMs = lockoutMs;
}

QString StrmQtClient::sunshineFingerprint(const QByteArray& body)
{
    QJsonObject answer;
    if (!Json::parseObject(body, &answer)) {
        return QString();
    }
    return CertPin::normalize(answer.value(QLatin1String("sunshineFingerprint")).toString());
}

int StrmQtClient::timePort(const QByteArray& body)
{
    QJsonObject answer;
    if (!Json::parseObject(body, &answer)) {
        return 0;
    }
    return Json::port(answer.value(QLatin1String("timePort")), 0);
}

Vouch StrmQtClient::askSunshine(const QString& host, int port, const QString& certFingerprint, const QString& token)
{
    PinnedHttp http(host, quint16(port), certFingerprint);
    HttpHeaders headers;
    if (!token.isEmpty()) {
        headers.append(qMakePair(QByteArray("Authorization"), QByteArray("Bearer " + token.toUtf8())));
    }
    HttpResponse response = http.get("/api/strmlight/host", headers, 3000);
    Vouch vouch;
    if (!response.ok()) {
        if (response.error == HttpResponse::CertMismatch) {
            vouch.kind = Vouch::CertChanged;
        }
        else {
            qWarning() << "StrmQt remote:" << response.message;
            vouch.kind = Vouch::Unreachable;
        }
        return vouch;
    }
    switch (response.status) {
    case 200:
        vouch.fingerprint = sunshineFingerprint(response.body);
        vouch.kind = vouch.fingerprint.isEmpty() ? Vouch::None : Vouch::Vouched;
        vouch.stream = HostStream::fromAnswer(response.body);
        vouch.timePort = timePort(response.body);
        break;
    case 401:
        vouch.kind = Vouch::Unpaired;
        break;
    case 404:
        // A StrmQt from before this does not know the request.
        vouch.kind = Vouch::None;
        break;
    default:
        qWarning() << "StrmQt answered" << response.status << "to /api/strmlight/host";
        vouch.kind = Vouch::Unreachable;
        break;
    }
    return vouch;
}

namespace {

StrmQtClient::SyncAnswer exchange(PinnedHttp& http, const QString& token, const QByteArray& path,
                                  const QByteArray* postBody, int timeoutMs = 1500)
{
    HttpHeaders headers;
    if (!token.isEmpty()) {
        headers.append(qMakePair(QByteArray("Authorization"), QByteArray("Bearer " + token.toUtf8())));
    }
    HttpResponse response = postBody ? http.postJson(path, *postBody, headers, timeoutMs) : http.get(path, headers, timeoutMs);
    StrmQtClient::SyncAnswer answer;
    if (!response.ok()) {
        return answer;
    }
    answer.status = response.status;
    if (response.status == 404) {
        answer.unknown = true;
    } else if (response.status == 200) {
        answer.ok = true;
        answer.body = response.body;
    }
    return answer;
}

}

StrmQtClient::SyncAnswer StrmQtClient::reportSync(PinnedHttp& http, const QString& token, const QByteArray& reportJson)
{
    return exchange(http, token, "/api/strmlight/sync", &reportJson);
}

StrmQtClient::SyncAnswer StrmQtClient::getSettings(PinnedHttp& http, const QString& token)
{
    return exchange(http, token, "/api/strmlight/settings", nullptr);
}

StrmQtClient::SyncAnswer StrmQtClient::postSettings(PinnedHttp& http, const QString& token, const QByteArray& json)
{
    return exchange(http, token, "/api/strmlight/settings", &json);
}

StrmQtClient::SyncAnswer StrmQtClient::subscribeAudio(PinnedHttp& http, const QString& token, const QByteArray& json)
{
    return exchange(http, token, "/api/strmlight/audio", &json, 3000);
}

const char* StrmQtClient::name(State state)
{
    switch (state) {
    case State::Connecting: return "CONNECTING";
    case State::Up: return "UP";
    case State::Down: return "DOWN";
    case State::Unpaired: return "UNPAIRED";
    case State::CertChanged: return "CERT_CHANGED";
    }
    return "?";
}

const char* StrmQtClient::name(Pairing pairing)
{
    switch (pairing) {
    case Pairing::Waiting: return "WAITING";
    case Pairing::WrongCode: return "WRONG_CODE";
    case Pairing::LockedOut: return "LOCKED_OUT";
    case Pairing::Unreachable: return "UNREACHABLE";
    case Pairing::CertChanged: return "CERT_CHANGED";
    case Pairing::Unsupported: return "UNSUPPORTED";
    }
    return "?";
}

}
