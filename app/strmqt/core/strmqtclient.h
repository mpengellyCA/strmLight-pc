#pragma once

#include "hoststream.h"
#include "serialexecutor.h"

#include <QByteArray>
#include <QString>

#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <random>

namespace StrmQt {

class PinnedHttp;

// What StrmQt says about its Sunshine (GET /api/strmlight/host), over the
// pinned certificate and with the token: the Sunshine StrmLight may stream
// from is the one StrmQt vouches for here, and no other.
struct Vouch
{
    enum Kind {
        // StrmQt vouches for the Sunshine with this certificate.
        Vouched,
        // StrmQt does not say (it could not read the certificate, or it is older).
        None,
        // StrmQt does not know this device's token.
        Unpaired,
        // StrmQt did not answer.
        Unreachable,
        // StrmQt presents a different certificate than the one that was paired.
        CertChanged,
    };

    Kind kind = Unreachable;
    // Lowercase hex; set when Vouched.
    QString fingerprint;
    // The stream's picture and sound as StrmQt sets them; unset when the
    // answer had none (a StrmQt from before this, or no answer).
    std::optional<HostStream> stream;
    // The UDP port of the host's clock; 0 when the answer gave none.
    int timePort = 0;

    QString toString() const;
};

// The control channel to StrmQt's Web Remote: one kept-alive HTTPS
// connection to a pinned certificate, with requests sent in order on a
// thread of its own.
//
// A button press is only worth sending while it is fresh, so nothing here
// retries late: a request that fails takes everything queued behind it with
// it.
//
// Pairing: this device shows a code of its own and asks StrmQt with it every
// 2 s until someone types it into StrmQt; StrmQt then hands out a token that
// stays good until the device is removed in StrmQt.
//
// A port of StrmQtClient.java in StrmLight for Android.
class StrmQtClient
{
public:
    enum class State {
        // Nothing has been tried yet.
        Connecting,
        Up,
        // StrmQt cannot be reached.
        Down,
        // StrmQt does not accept this device: it was removed in StrmQt, or
        // was never paired. Nothing more is sent until it is paired again.
        Unpaired,
        // StrmQt presents a different certificate than the one that was paired.
        CertChanged,
    };

    // How pairing is going; see startPairing.
    enum class Pairing {
        // StrmQt is waiting for the code to be typed in. The code belongs on screen.
        Waiting,
        // A code was typed into StrmQt, but not this one. Still asking with the same code.
        WrongCode,
        // Too many wrong codes from this address; asking again in 30 s.
        LockedOut,
        // StrmQt stopped answering. Still asking.
        Unreachable,
        // StrmQt presents a different certificate. Pairing has stopped.
        CertChanged,
        // This StrmQt does not know StrmLight pairing (it is older). Pairing has stopped.
        Unsupported,
    };

    // Called on the client's own thread, only when the state changes.
    using StateListener = std::function<void(State)>;

    struct PairingListener
    {
        // Called on the client's own thread, only when the status changes.
        std::function<void(Pairing)> onPairing;
        // Paired, and pairing has stopped. `token` is empty when StrmQt asks
        // for no pairing. `sunshineFingerprint` is the certificate StrmQt
        // vouches for as its Sunshine's, from the answer to the code; empty
        // when that answer did not say (or there was none), and askSunshine
        // has to ask.
        std::function<void(const QString& token, const QString& sunshineFingerprint)> onPaired;
    };

    // What /api/strmlight/sync or /api/strmlight/settings was answered.
    struct SyncAnswer
    {
        // The host does not know the request: a StrmQt from before it.
        bool unknown = false;
        // The answer's body; empty unless it was a 200.
        QByteArray body;
        bool ok = false;
        // The HTTP status; 0 when there was no answer.
        int status = 0;
    };

    // A press older than this when its turn comes is dropped, not sent.
    static constexpr int kMaxActionAgeMs = 700;
    // StrmQt closes a connection idle for 60 s; this keeps ours open.
    static constexpr int kKeepAliveMs = 20000;
    static constexpr int kRetryWhenDownMs = 2000;
    // How often pairing asks StrmQt whether the code has been typed in.
    static constexpr int kPairPollMs = 2000;
    // How long pairing waits after a 429; StrmQt sends no Retry-After.
    static constexpr int kPairLockoutMs = 30000;
    // StrmQt shows at most this much of the device name.
    static constexpr int kMaxDeviceName = 40;

    // `token` is the token pairing gave, or empty when there is none (yet).
    StrmQtClient(QString host, int port, QString certFingerprint, QString token, StateListener listener = {});
    ~StrmQtClient(); // stops

    StrmQtClient(const StrmQtClient&) = delete;
    StrmQtClient& operator=(const StrmQtClient&) = delete;

    // A fresh pairing code: four digits.
    static QString newPairingCode(std::mt19937& random);
    static QString newPairingCode();

    // The device name as sent in X-StrmLight: printable, on one line, at
    // most 40 characters, and never empty (an empty header would make the
    // request a phone's).
    static QString deviceHeader(const QString& name);

    // Opens the connection and checks the token, so the first press does not pay for it.
    void start();

    // Stops everything, pairing included. Nothing is sent afterwards.
    void stop();

    // Requests queued or in flight.
    int pending() const;

    // Queues a button press. A repeat of a held button is skipped when
    // anything is still queued, so repeats never pile up and run on after
    // release.
    void send(const QString& action, bool repeat);

    // Pairs by showing a code: first asks whether pairing is needed at all
    // (a token this client already holds may still be good), then asks
    // StrmQt with `code` every 2 s until someone types it in. Runs until it
    // succeeds, until it cannot go on (a changed certificate, an older
    // StrmQt), or until stop().
    void startPairing(const QString& code, const QString& deviceName, PairingListener listener);

    // Asks the StrmQt at host:port, over the pinned certificate, which
    // Sunshine is its own, and how it sets the stream. Blocks, so never on
    // the main thread; one request, no retries, at most 3 s.
    // `token` is empty when StrmQt asks for no pairing.
    static Vouch askSunshine(const QString& host, int port, const QString& certFingerprint, const QString& token);

    // Tells StrmQt how this player is playing (POST /api/strmlight/sync; the
    // v2 report is PlayTogether's), over `http` on the calling thread (the
    // thread that owns `http`). Never throws.
    static SyncAnswer reportSync(PinnedHttp& http, const QString& token, const QByteArray& reportJson);

    // This player's settings on the host (GET /api/strmlight/settings).
    static SyncAnswer getSettings(PinnedHttp& http, const QString& token);
    // Changes this player's settings on the host (POST
    // /api/strmlight/settings); the body answered is the new settings.
    static SyncAnswer postSettings(PinnedHttp& http, const QString& token, const QByteArray& json);
    // Subscribes to the host's own sound (POST /api/strmlight/audio; see
    // audiosubscribe.h). The host makes its encoder before it answers, so
    // this waits up to 3 s. The answer holds the session key: never log it.
    static SyncAnswer subscribeAudio(PinnedHttp& http, const QString& token, const QByteArray& json);

    // Test hooks, set before startPairing.
    void setPairIntervals(int pollMs, int lockoutMs);

    // The vouched fingerprint in a StrmQt answer; empty when it is absent or not one.
    static QString sunshineFingerprint(const QByteArray& body);
    // The "timePort" of a StrmQt answer: a UDP port, or 0 when there is none.
    static int timePort(const QByteArray& body);

    static const char* name(State state);
    static const char* name(Pairing pairing);

private:
    struct Impl;
    std::shared_ptr<Impl> m_Impl;
};

}
