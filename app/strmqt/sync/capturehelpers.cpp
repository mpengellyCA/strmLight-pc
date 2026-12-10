#include "capturehelpers.h"

#include "mediaschedule.h"

namespace StrmQt {

int CaptureSchedule::jumpFrames(qint64 errorNs, int rate, qint64 jumpNs, bool resync)
{
    return MediaSchedule::correction(errorNs, rate, resync ? 0 : jumpNs);
}

}
