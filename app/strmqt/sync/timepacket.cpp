#include "timepacket.h"

#include <QtEndian>

#include <cstring>

namespace StrmQt {

namespace {

constexpr char kMagic[4] = {'S', 'T', 'Q', 'T'};
constexpr quint8 kVersion = 1;
constexpr quint8 kRequest = 1;
constexpr quint8 kReply = 2;

QByteArray encode(quint8 kind, quint32 sequence, qint64 t1, qint64 t2, qint64 t3, qint64 clockId)
{
    QByteArray out(TimePacket::kSize, '\0');
    uchar* p = reinterpret_cast<uchar*>(out.data());
    std::memcpy(p, kMagic, 4);
    p[4] = kVersion;
    p[5] = kind;
    qToBigEndian<quint32>(sequence, p + 8);
    qToBigEndian<qint64>(t1, p + 16);
    qToBigEndian<qint64>(t2, p + 24);
    qToBigEndian<qint64>(t3, p + 32);
    qToBigEndian<qint64>(clockId, p + 40);
    return out;
}

}

QByteArray TimePacket::request(quint32 sequence, qint64 t1)
{
    return encode(kRequest, sequence, t1, 0, 0, 0);
}

QByteArray TimePacket::reply(const TimePacket& request, qint64 t2, qint64 t3, qint64 clockId)
{
    return encode(kReply, request.sequence, request.t1, t2, t3, clockId);
}

std::optional<TimePacket> TimePacket::parse(const QByteArray& data)
{
    if (data.size() != kSize) {
        return std::nullopt;
    }
    const uchar* p = reinterpret_cast<const uchar*>(data.constData());
    if (std::memcmp(p, kMagic, 4) != 0 || p[4] != kVersion || (p[5] != kRequest && p[5] != kReply)) {
        return std::nullopt;
    }
    TimePacket packet;
    packet.isReply = p[5] == kReply;
    packet.sequence = qFromBigEndian<quint32>(p + 8);
    packet.t1 = qFromBigEndian<qint64>(p + 16);
    packet.t2 = qFromBigEndian<qint64>(p + 24);
    packet.t3 = qFromBigEndian<qint64>(p + 32);
    packet.clockId = qFromBigEndian<qint64>(p + 40);
    return packet;
}

}
