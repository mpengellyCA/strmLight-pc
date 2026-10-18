#include "sunshinevouch.h"
#include "certpin.h"
#include "strmqtclient.h"

namespace StrmQt {
namespace SunshineVouch {

Launch atLaunch(const QString& stored, const QString& presented)
{
    if (CertPin::normalize(stored).isEmpty()) {
        return Launch::Ask;
    }
    return CertPin::matches(stored, presented) ? Launch::Stream : Launch::NotStrmQt;
}

Launch atEveryLaunch(const QString& stored, const Vouch& answer, const QString& presented)
{
    if (CertPin::normalize(stored).isEmpty()) {
        return afterAsking(answer, presented);
    }
    if (answer.kind == Vouch::Vouched && !CertPin::matches(answer.fingerprint, stored)) {
        return Launch::NotStrmQt;
    }
    return atLaunch(stored, presented);
}

Launch afterAsking(const Vouch& answer, const QString& presented)
{
    switch (answer.kind) {
    case Vouch::Vouched:
        return CertPin::matches(answer.fingerprint, presented) ? Launch::Stream : Launch::NotStrmQt;
    case Vouch::None:
        return Launch::Unvouched;
    case Vouch::Unpaired:
        return Launch::Unpaired;
    case Vouch::CertChanged:
        return Launch::CertChanged;
    case Vouch::Unreachable:
    default:
        return Launch::Retry;
    }
}

const char* name(Launch launch)
{
    switch (launch) {
    case Launch::Stream: return "STREAM";
    case Launch::Ask: return "ASK";
    case Launch::NotStrmQt: return "NOT_STRMQT";
    case Launch::Unvouched: return "UNVOUCHED";
    case Launch::Unpaired: return "UNPAIRED";
    case Launch::CertChanged: return "CERT_CHANGED";
    case Launch::Retry: return "RETRY";
    }
    return "?";
}

}
}
