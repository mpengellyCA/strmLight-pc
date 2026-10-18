#pragma once

#include <QString>

namespace StrmQt {

struct Vouch;

// StrmLight streams only from the Sunshine its StrmQt vouches for. StrmQt
// names its Sunshine's certificate (SHA-256 of the DER) over the Web
// Remote, which is pinned and needs the token; StrmLight compares that with
// the certificate Moonlight pinned for the Sunshine it paired with. A plain
// Sunshine, or StrmQt's desktop Sunshine on the same machine, is refused.
namespace SunshineVouch {

// What the launcher does with the paired, online Sunshine.
enum class Launch {
    // It is the Sunshine StrmQt vouches for: stream.
    Stream,
    // Nothing is stored: StrmQt's answer decides.
    Ask,
    // Not the Sunshine StrmQt vouches for: refuse, and offer pairing again.
    NotStrmQt,
    // StrmQt does not say which Sunshine is its own: refuse; StrmQt needs updating.
    Unvouched,
    // StrmQt does not know this device any more: pair again.
    Unpaired,
    // StrmQt's Web Remote presents another certificate: pair again.
    CertChanged,
    // StrmQt did not answer: the attempt fails, and is tried again as any other.
    Retry,
};

// Before streaming, with the fingerprint stored at pairing (empty when there
// is none) and that of the certificate Moonlight pinned for the Sunshine it
// is about to stream from.
Launch atLaunch(const QString& stored, const QString& presented);

// After asking StrmQt, as the launcher does before every stream. With
// nothing stored, the answer decides, as afterAsking. With a fingerprint
// stored, an answer naming another certificate is refused; any other answer
// (StrmQt unreachable, no fingerprint in it, a 401, a changed Web Remote
// certificate) leaves the decision to the stored fingerprint.
Launch atEveryLaunch(const QString& stored, const Vouch& answer, const QString& presented);

// After asking StrmQt, because nothing was stored.
Launch afterAsking(const Vouch& answer, const QString& presented);

const char* name(Launch launch);

}

}
