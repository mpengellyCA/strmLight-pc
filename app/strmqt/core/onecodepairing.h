#pragma once

#include "serialexecutor.h"
#include "streampairer.h"
#include "strmqtclient.h"

#include <QString>

#include <functional>
#include <memory>

namespace StrmQt {

// Pairs both halves with one code: the stream (Moonlight pairing with the
// StrmQt host's Sunshine, the code as Moonlight's PIN) and the remote
// (StrmQt's Web Remote, polled with the same code). Someone types the code
// into StrmQt once; StrmQt arms its Web Remote with it and enters it into
// its Sunshine, so both halves finish from that one entry.
//
// Each half retries by itself while this runs and is not paused: the stream
// every 5 s after a refusal (1 s after a wrong PIN), the remote as
// StrmQtClient::startPairing does. While paused, nothing new is sent; a
// Moonlight request already waiting on the host is left to finish.
//
// Both halves paired is not yet done: StrmQt has to vouch for the Sunshine
// the stream half paired with (see SunshineVouch). It names its Sunshine's
// certificate in the answer to the code, or, when no code was needed, when
// asked; a Sunshine it does not vouch for stops pairing.
//
// All state lives on one thread of its own; the listener is called there.
// A port of OneCodePairing.java in StrmLight for Android.
class OneCodePairing
{
public:
    enum class StreamState {
        // The first request to Sunshine is on its way.
        Starting,
        // Sunshine holds the pairing request and waits for the code.
        Waiting,
        // Sunshine has another pairing attempt open; trying again every 5 s.
        SessionPending,
        // A different code reached Sunshine; asking again with the same code.
        WrongPin,
        // Sunshine refused; trying again in 5 s.
        Refused,
        // Sunshine does not answer; trying again in 5 s.
        Unreachable,
        Paired,
    };

    enum class RemoteState {
        // Reading the Web Remote's certificate.
        Starting,
        // StrmQt waits for the code to be typed in.
        Waiting,
        // A different code was typed into StrmQt; still asking with this one.
        WrongCode,
        // Too many wrong codes; asking again in 30 s.
        LockedOut,
        // The Web Remote does not answer; still trying.
        Unreachable,
        Paired,
        // Stops pairing: the certificate changed while pairing.
        CertChanged,
        // Stops pairing: the certificate is not the one the host announced.
        CertNotAnnounced,
        // Stops pairing: this StrmQt cannot pair by code.
        Unsupported,
        // Stops pairing: the stream paired with a Sunshine StrmQt does not vouch for.
        SunshineNotStrmQt,
        // Stops pairing: StrmQt does not say which Sunshine is its own; it needs updating.
        SunshineUnvouched,
    };

    // Where to pair.
    struct Target
    {
        QString host;
        int remotePort = 0;
        int sunshinePort = 0;
        // The fingerprint discovery announced; empty when there is none to compare.
        QString announcedFingerprint;
        // A token from an earlier pairing, sent only to the certificate it was paired over.
        QString knownToken;
        QString knownFingerprint;
    };

    // What both halves gave.
    struct Result
    {
        QString computerUuid;
        QString computerName;
        // The Web Remote token; empty when StrmQt asks for no pairing.
        QString token;
        QString fingerprint;
        // The certificate StrmQt vouches for as its Sunshine's, which the stream paired with.
        QString sunshineFingerprint;
    };

    struct Listener
    {
        std::function<void(StreamState, const QString& detail)> onStream;
        std::function<void(RemoteState)> onRemote;
        // Both halves are paired; everything has stopped.
        std::function<void(const Result&)> onDone;
        // Pairing cannot go on (see RemoteState). Everything has stopped.
        std::function<void(RemoteState why)> onStopped;
    };

    static constexpr int kStreamRetryMs = 5000;
    static constexpr int kWrongPinRetryMs = 1000;
    // A Moonlight request unanswered this long is waiting on the host for the PIN.
    static constexpr int kWaitingAfterMs = 1500;
    static constexpr int kRemoteRetryMs = 2000;
    static constexpr int kFetchTimeoutMs = 4000;

    struct Intervals
    {
        int streamRetryMs = kStreamRetryMs;
        int wrongPinRetryMs = kWrongPinRetryMs;
        int waitingAfterMs = kWaitingAfterMs;
        int remoteRetryMs = kRemoteRetryMs;
        int pairPollMs = StrmQtClient::kPairPollMs;
        int pairLockoutMs = StrmQtClient::kPairLockoutMs;
    };

    OneCodePairing(Target target, QString code, QString deviceName, std::shared_ptr<StreamPairer> pairer,
                   Listener listener, Intervals intervals);
    OneCodePairing(Target target, QString code, QString deviceName, std::shared_ptr<StreamPairer> pairer,
                   Listener listener);
    ~OneCodePairing(); // stops

    OneCodePairing(const OneCodePairing&) = delete;
    OneCodePairing& operator=(const OneCodePairing&) = delete;

    void start();
    // Nothing new is sent until resume().
    void pause();
    void resume();
    // A fresh code: the remote asks with it at once, the stream from its next attempt.
    void setCode(const QString& code);
    // Stops everything. A Moonlight request waiting on the host is left to finish by itself.
    void stop();

    static const char* name(StreamState state);
    static const char* name(RemoteState state);

private:
    struct Impl;
    std::shared_ptr<Impl> m_Impl;
};

}
