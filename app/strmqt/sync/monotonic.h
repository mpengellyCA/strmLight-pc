#pragma once

#include <QElapsedTimer>
#include <QtGlobal>

namespace StrmQt {

// This machine's monotonic clock in nanoseconds: the local timeline every
// sync class measures against. Only differences between readings mean
// anything; it never jumps with the wall clock.
inline qint64 nowNs()
{
    static_assert(sizeof(qint64) == 8, "nanoseconds need 64 bits");
    static const QElapsedTimer epoch = [] {
        QElapsedTimer timer;
        timer.start();
        return timer;
    }();
    return epoch.nsecsElapsed();
}

}
