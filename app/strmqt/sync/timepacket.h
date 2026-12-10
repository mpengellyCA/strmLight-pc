#pragma once

#include <QByteArray>
#include <QtGlobal>

#include <optional>

namespace StrmQt {

// One datagram of StrmQt's time exchange (StrmQt's remote/TimeService.h): the
// four times of NTP, in 48 bytes, big-endian.
//
//    0 "STQT"   4 version (1)   5 kind (1 request, 2 reply)   6 flags (0)
//    8 sequence, echoed   12 reserved   16 t1, echoed   24 t2   32 t3
//   40 clockId
//
// t1 is the asker's send time, echoed unread; t2 and t3 are when the answerer
// received the request and sent the reply, on its monotonic clock in
// nanoseconds. clockId names the answerer's timeline: it changes when that
// clock starts over.
struct TimePacket
{
    static constexpr int kSize = 48;

    quint32 sequence = 0;
    qint64 t1 = 0;
    qint64 t2 = 0;
    qint64 t3 = 0;
    qint64 clockId = 0;
    bool isReply = false;

    static QByteArray request(quint32 sequence, qint64 t1);
    // The reply to `request`, received at t2 and sent at t3.
    static QByteArray reply(const TimePacket& request, qint64 t2, qint64 t3, qint64 clockId);
    // The packet in `data`, or nothing for anything that is not one.
    static std::optional<TimePacket> parse(const QByteArray& data);
};

}
