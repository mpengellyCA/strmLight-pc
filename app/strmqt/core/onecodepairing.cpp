#include "onecodepairing.h"
#include "certpin.h"

#include <QtDebug>

#include <optional>

namespace StrmQt {

using namespace std::chrono;

QString StreamPairer::Outcome::toString() const
{
    static const char* const results[] = {"PAIRED", "ALREADY_PAIRED", "SESSION_PENDING", "WRONG_PIN", "REFUSED",
                                          "UNREACHABLE"};
    QString out = QString::fromLatin1(results[int(result)]);
    if (!detail.isEmpty()) {
        out += QStringLiteral(" (") + detail + QLatin1Char(')');
    }
    return out;
}

struct OneCodePairing::Impl : std::enable_shared_from_this<Impl>
{
    Impl(Target target, QString code, QString deviceName, std::shared_ptr<StreamPairer> pairer, Listener listener,
         Intervals intervals)
        : target(std::move(target)),
          deviceName(std::move(deviceName)),
          pairer(std::move(pairer)),
          listener(std::move(listener)),
          intervals(intervals),
          control("StrmQt pairing"),
          code(std::move(code))
    {
    }

    const Target target;
    const QString deviceName;
    const std::shared_ptr<StreamPairer> pairer;
    const Listener listener;
    const Intervals intervals;
    SerialExecutor control;

    // Everything below is touched on the control thread only.
    QString code;
    bool started = false;
    bool paused = false;
    bool stopped = false;

    std::optional<StreamState> streamState;
    std::optional<StreamPairer::Outcome> streamPaired;
    bool streamInFlight = false;
    int streamAttempt = 0;
    SerialExecutor::TaskId streamRetry = 0;

    std::optional<RemoteState> remoteState;
    QString fingerprint;
    bool fetching = false;
    std::shared_ptr<StrmQtClient> client;
    int remoteGeneration = 0;
    SerialExecutor::TaskId remoteRetry = 0;
    bool remotePaired = false;
    QString token;
    // The token startClient offered StrmQt, and whether StrmQt refused to vouch with it.
    QString heldToken;
    bool heldTokenRefused = false;

    QString vouched;
    bool vouching = false;

    std::weak_ptr<Impl> weak() { return weak_from_this(); }

    void post(std::function<void(Impl&)> task)
    {
        std::weak_ptr<Impl> w = weak();
        control.post([w, task]() {
            if (auto self = w.lock()) {
                task(*self);
            }
        });
    }

    SerialExecutor::TaskId schedule(int delayMs, std::function<void(Impl&)> task)
    {
        std::weak_ptr<Impl> w = weak();
        return control.schedule(milliseconds(delayMs), [w, task]() {
            if (auto self = w.lock()) {
                task(*self);
            }
        });
    }

    bool active() const { return started && !paused && !stopped; }

    void kick()
    {
        if (!active()) {
            return;
        }
        kickStream();
        kickRemote();
    }

    void halt()
    {
        stopped = true;
        stopRemote();
        control.cancel(streamRetry);
        streamRetry = 0;
    }

    // The stream half

    void kickStream()
    {
        if (streamPaired || streamInFlight || streamRetry != 0) {
            return;
        }
        streamInFlight = true;
        int attempt = ++streamAttempt;
        QString pin = code;
        std::weak_ptr<Impl> w = weak();
        std::shared_ptr<StreamPairer> p = pairer;
        Target t = target;
        SerialExecutor::runDetached("StrmQt pair req", [w, p, t, pin]() {
            StreamPairer::Outcome outcome = p->pair(t.host, t.sunshinePort, pin);
            if (auto self = w.lock()) {
                self->post([outcome](Impl& me) { me.streamAnswered(outcome); });
            }
        });
        schedule(intervals.waitingAfterMs, [attempt](Impl& me) {
            if (me.streamInFlight && attempt == me.streamAttempt && !me.streamPaired && !me.stopped) {
                me.setStream(StreamState::Waiting, QString());
            }
        });
    }

    void streamAnswered(const StreamPairer::Outcome& outcome)
    {
        streamInFlight = false;
        qInfo() << "StrmQt stream pairing:" << outcome.toString();
        if (stopped) {
            return;
        }
        if (outcome.paired()) {
            streamPaired = outcome;
            setStream(StreamState::Paired, QString());
            checkDone();
            return;
        }
        int delay = intervals.streamRetryMs;
        switch (outcome.result) {
        case StreamPairer::Result::SessionPending:
            setStream(StreamState::SessionPending, outcome.detail);
            break;
        case StreamPairer::Result::WrongPin:
            setStream(StreamState::WrongPin, outcome.detail);
            delay = intervals.wrongPinRetryMs;
            break;
        case StreamPairer::Result::Unreachable:
            setStream(StreamState::Unreachable, outcome.detail);
            break;
        case StreamPairer::Result::Refused:
        default:
            setStream(StreamState::Refused, outcome.detail);
            break;
        }
        if (!paused) {
            streamRetry = schedule(delay, [](Impl& me) {
                me.streamRetry = 0;
                me.kick();
            });
        }
    }

    void setStream(StreamState next, const QString& detail)
    {
        // The same failure again is not news; Waiting after it is.
        if (!streamState || *streamState != next) {
            streamState = next;
            if (listener.onStream) {
                listener.onStream(next, detail);
            }
        }
    }

    // The remote half

    void kickRemote()
    {
        if (remotePaired) {
            if (vouched.isEmpty()) {
                askVouch();
            }
            return;
        }
        if (client || fetching || remoteRetry != 0) {
            return;
        }
        if (fingerprint.isEmpty()) {
            fetchCertificate();
        }
        else {
            startClient();
        }
    }

    void retryRemoteLater()
    {
        if (!paused) {
            remoteRetry = schedule(intervals.remoteRetryMs, [](Impl& me) {
                me.remoteRetry = 0;
                me.kick();
            });
        }
    }

    // Pins whatever certificate the Web Remote presents now: pairing is
    // where a new one is accepted.
    void fetchCertificate()
    {
        fetching = true;
        int generation = remoteGeneration;
        std::weak_ptr<Impl> w = weak();
        QString host = target.host;
        quint16 port = quint16(target.remotePort);
        SerialExecutor::runDetached("StrmQt cert", [w, host, port, generation]() {
            QString presented = CertPin::fetch(host, port, kFetchTimeoutMs);
            if (presented.isEmpty()) {
                qWarning() << "StrmQt pairing: no certificate from" << host << port;
            }
            if (auto self = w.lock()) {
                self->post([generation, presented](Impl& me) { me.certificateFetched(generation, presented); });
            }
        });
    }

    void certificateFetched(int generation, const QString& presented)
    {
        fetching = false;
        if (stopped) {
            return;
        }
        if (presented.isEmpty()) {
            setRemote(RemoteState::Unreachable);
            retryRemoteLater();
            return;
        }
        if (!target.announcedFingerprint.isEmpty() && !CertPin::matches(target.announcedFingerprint, presented)) {
            qWarning() << "StrmQt pairing: the Web Remote presents" << presented << ", the host announced"
                       << target.announcedFingerprint;
            remoteFailed(RemoteState::CertNotAnnounced);
            return;
        }
        fingerprint = presented;
        if (generation == remoteGeneration && active()) {
            startClient();
        }
        else {
            kick();
        }
    }

    void startClient()
    {
        QString held = !heldTokenRefused && CertPin::matches(fingerprint, target.knownFingerprint)
                ? target.knownToken : QString();
        heldToken = held;
        auto c = std::make_shared<StrmQtClient>(target.host, target.remotePort, fingerprint, held);
        c->setPairIntervals(intervals.pairPollMs, intervals.pairLockoutMs);
        client = c;
        std::weak_ptr<Impl> w = weak();
        std::weak_ptr<StrmQtClient> wc = c;
        StrmQtClient::PairingListener pairing;
        pairing.onPairing = [w, wc](StrmQtClient::Pairing status) {
            if (auto self = w.lock()) {
                self->post([wc, status](Impl& me) {
                    if (!wc.expired() && wc.lock() == me.client) {
                        me.remotePairing(status);
                    }
                });
            }
        };
        pairing.onPaired = [w, wc](const QString& newToken, const QString& sunshine) {
            if (auto self = w.lock()) {
                self->post([wc, newToken, sunshine](Impl& me) {
                    if (!wc.expired() && wc.lock() == me.client) {
                        me.remotePairedNow(newToken, sunshine);
                    }
                });
            }
        };
        c->startPairing(code, deviceName, pairing);
    }

    void remotePairing(StrmQtClient::Pairing status)
    {
        switch (status) {
        case StrmQtClient::Pairing::Waiting:
            setRemote(RemoteState::Waiting);
            break;
        case StrmQtClient::Pairing::WrongCode:
            setRemote(RemoteState::WrongCode);
            break;
        case StrmQtClient::Pairing::LockedOut:
            setRemote(RemoteState::LockedOut);
            break;
        case StrmQtClient::Pairing::Unreachable:
            setRemote(RemoteState::Unreachable);
            break;
        case StrmQtClient::Pairing::CertChanged:
            remoteFailed(RemoteState::CertChanged);
            break;
        case StrmQtClient::Pairing::Unsupported:
            remoteFailed(RemoteState::Unsupported);
            break;
        }
    }

    void remotePairedNow(const QString& newToken, const QString& sunshine)
    {
        remotePaired = true;
        token = newToken;
        stopRemote();
        setRemote(RemoteState::Paired);
        if (!sunshine.isEmpty()) {
            vouched = sunshine;
            checkDone();
        }
        else {
            // No code was needed, or the answer to it did not say.
            askVouch();
        }
    }

    // StrmQt vouching for its Sunshine

    void askVouch()
    {
        if (vouching || remoteRetry != 0 || !active()) {
            return;
        }
        vouching = true;
        std::weak_ptr<Impl> w = weak();
        QString host = target.host;
        int port = target.remotePort;
        QString pin = fingerprint;
        QString askToken = token;
        SerialExecutor::runDetached("StrmQt vouch", [w, host, port, pin, askToken]() {
            Vouch answer = StrmQtClient::askSunshine(host, port, pin, askToken);
            if (auto self = w.lock()) {
                self->post([answer](Impl& me) { me.vouchAnswered(answer); });
            }
        });
    }

    void vouchAnswered(const Vouch& answer)
    {
        vouching = false;
        qInfo() << "StrmQt vouches for:" << answer.toString();
        if (stopped || !remotePaired) {
            return;
        }
        switch (answer.kind) {
        case Vouch::Vouched:
            vouched = answer.fingerprint;
            setRemote(RemoteState::Paired);
            checkDone();
            break;
        case Vouch::Unpaired:
            if (!token.isEmpty() && token == heldToken) {
                // A token from an earlier pairing that StrmQt will not vouch
                // with: pair by code, whose answer names the Sunshine.
                heldTokenRefused = true;
                remotePaired = false;
                token.clear();
                setRemote(RemoteState::Starting);
                kick();
            }
            else {
                remoteFailed(RemoteState::SunshineUnvouched);
            }
            break;
        case Vouch::CertChanged:
            remoteFailed(RemoteState::CertChanged);
            break;
        case Vouch::None:
            remoteFailed(RemoteState::SunshineUnvouched);
            break;
        case Vouch::Unreachable:
        default:
            setRemote(RemoteState::Unreachable);
            retryRemoteLater();
            break;
        }
    }

    void remoteFailed(RemoteState why)
    {
        setRemote(why);
        halt();
        if (listener.onStopped) {
            listener.onStopped(why);
        }
    }

    void stopRemote()
    {
        remoteGeneration++;
        if (client) {
            client->stop();
            client.reset();
        }
        control.cancel(remoteRetry);
        remoteRetry = 0;
    }

    void setRemote(RemoteState next)
    {
        if (!remoteState || *remoteState != next) {
            remoteState = next;
            if (listener.onRemote) {
                listener.onRemote(next);
            }
        }
    }

    void checkDone()
    {
        if (!streamPaired || !remotePaired || vouched.isEmpty() || stopped) {
            return;
        }
        if (!CertPin::matches(vouched, streamPaired->certFingerprint)) {
            qWarning() << "StrmQt pairing: the stream paired with a Sunshine presenting"
                       << streamPaired->certFingerprint << "; StrmQt vouches for" << vouched;
            remoteFailed(RemoteState::SunshineNotStrmQt);
            return;
        }
        halt();
        if (listener.onDone) {
            Result result;
            result.computerUuid = streamPaired->uuid;
            result.computerName = streamPaired->name;
            result.token = token;
            result.fingerprint = fingerprint;
            result.sunshineFingerprint = vouched;
            listener.onDone(result);
        }
    }
};

OneCodePairing::OneCodePairing(Target target, QString code, QString deviceName, std::shared_ptr<StreamPairer> pairer,
                               Listener listener, Intervals intervals)
    : m_Impl(std::make_shared<Impl>(std::move(target), std::move(code), std::move(deviceName), std::move(pairer),
                                    std::move(listener), intervals))
{
}

OneCodePairing::OneCodePairing(Target target, QString code, QString deviceName, std::shared_ptr<StreamPairer> pairer,
                               Listener listener)
    : OneCodePairing(std::move(target), std::move(code), std::move(deviceName), std::move(pairer),
                     std::move(listener), Intervals())
{
}

OneCodePairing::~OneCodePairing()
{
    stop();
}

void OneCodePairing::start()
{
    m_Impl->post([](Impl& me) {
        me.started = true;
        me.setStream(StreamState::Starting, QString());
        me.setRemote(RemoteState::Starting);
        me.kick();
    });
}

void OneCodePairing::pause()
{
    m_Impl->post([](Impl& me) {
        me.paused = true;
        me.stopRemote();
        me.control.cancel(me.streamRetry);
        me.streamRetry = 0;
    });
}

void OneCodePairing::resume()
{
    m_Impl->post([](Impl& me) {
        me.paused = false;
        me.kick();
    });
}

void OneCodePairing::setCode(const QString& newCode)
{
    m_Impl->post([newCode](Impl& me) {
        me.code = newCode;
        if (!me.remotePaired && me.client) {
            me.stopRemote();
            me.kick();
        }
        if (!me.streamPaired && me.streamRetry != 0) {
            // Waiting to retry; go now, with the new code.
            me.control.cancel(me.streamRetry);
            me.streamRetry = 0;
            me.kick();
        }
    });
}

void OneCodePairing::stop()
{
    std::shared_ptr<Impl> impl = m_Impl;
    // The last task holds the state, so the clients stop on the control thread.
    impl->control.post([impl]() {
        impl->halt();
        impl->control.shutdown();
    });
    impl->control.shutdown();
}

const char* OneCodePairing::name(StreamState state)
{
    switch (state) {
    case StreamState::Starting: return "STARTING";
    case StreamState::Waiting: return "WAITING";
    case StreamState::SessionPending: return "SESSION_PENDING";
    case StreamState::WrongPin: return "WRONG_PIN";
    case StreamState::Refused: return "REFUSED";
    case StreamState::Unreachable: return "UNREACHABLE";
    case StreamState::Paired: return "PAIRED";
    }
    return "?";
}

const char* OneCodePairing::name(RemoteState state)
{
    switch (state) {
    case RemoteState::Starting: return "STARTING";
    case RemoteState::Waiting: return "WAITING";
    case RemoteState::WrongCode: return "WRONG_CODE";
    case RemoteState::LockedOut: return "LOCKED_OUT";
    case RemoteState::Unreachable: return "UNREACHABLE";
    case RemoteState::Paired: return "PAIRED";
    case RemoteState::CertChanged: return "CERT_CHANGED";
    case RemoteState::CertNotAnnounced: return "CERT_NOT_ANNOUNCED";
    case RemoteState::Unsupported: return "UNSUPPORTED";
    case RemoteState::SunshineNotStrmQt: return "SUNSHINE_NOT_STRMQT";
    case RemoteState::SunshineUnvouched: return "SUNSHINE_UNVOUCHED";
    }
    return "?";
}

}
