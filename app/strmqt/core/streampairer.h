#pragma once

#include <QString>

namespace StrmQt {

// The stream half of pairing: Moonlight pairing with the StrmQt host's
// Sunshine, with the code on screen as Moonlight's PIN. MoonlightPairer is
// the real one; tests use a fake.
class StreamPairer
{
public:
    enum class Result {
        // Paired just now: the code was entered on the host.
        Paired,
        // This device was already paired with that Sunshine.
        AlreadyPaired,
        // Sunshine already has a pairing attempt waiting from a Moonlight
        // client ("409 A pairing session with this uniqueid already exists").
        SessionPending,
        // A different PIN was entered on the host.
        WrongPin,
        // Sunshine refused the pairing for another reason.
        Refused,
        // Sunshine could not be reached at that address and port.
        Unreachable,
    };

    struct Outcome
    {
        Result result = Result::Refused;
        // Moonlight's key for the computer (Sunshine's uniqueid); set when paired.
        QString uuid;
        // The computer's name as Sunshine gives it; set when paired.
        QString name;
        // The certificate of the Sunshine this paired with (lowercase hex
        // SHA-256); set when paired, empty when not known. StrmQt has to
        // vouch for it before anything streams from it.
        QString certFingerprint;
        // What went wrong, for the log and the screen; may be empty.
        QString detail;

        static Outcome of(Result result, const QString& detail = QString())
        {
            Outcome outcome;
            outcome.result = result;
            outcome.detail = detail;
            return outcome;
        }

        bool paired() const { return result == Result::Paired || result == Result::AlreadyPaired; }

        QString toString() const;
    };

    virtual ~StreamPairer() = default;

    // Pairs with the Sunshine whose base port is `port` on `host`. Blocks: a
    // Moonlight pairing waits on the host until the PIN is entered there.
    // Called on a worker thread; must not throw.
    virtual Outcome pair(const QString& host, int port, const QString& pin) = 0;
};

}
