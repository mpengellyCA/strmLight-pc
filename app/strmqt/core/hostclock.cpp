#include "hostclock.h"
#include "monotonic.h"
#include "timepacket.h"

#include <QDebug>
#include <QHostAddress>
#include <QHostInfo>
#include <QUdpSocket>

#include <chrono>

namespace StrmQt {

HostClock::HostClock(QString host, quint16 port) : m_Host(std::move(host)), m_Port(port)
{
}

HostClock::~HostClock()
{
    stop();
}

void HostClock::start()
{
    if (!m_Thread.joinable() && !m_Stopped) {
        m_Thread = std::thread([this]() { run(); });
    }
}

void HostClock::stop()
{
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        m_Stopped = true;
    }
    m_Wake.notify_all();
    if (m_Thread.joinable()) {
        m_Thread.join();
    }
}

std::optional<ClockEstimate::Result> HostClock::estimate() const
{
    return m_Estimate.estimate();
}

std::optional<qint64> HostClock::clockId() const
{
    return m_Estimate.clockId();
}

std::optional<qint64> HostClock::hostNow() const
{
    auto result = estimate();
    return result ? std::optional<qint64>(result->at(nowNs())) : std::nullopt;
}

QString HostClock::describe() const
{
    auto r = estimate();
    if (!r) {
        return "StrmQt clock: measuring";
    }
    return QString::fromUtf8("StrmQt clock: ±%1 ms (RTT %2 ms, scatter %3 ms, %4%5 ppm)")
            .arg(r->minDelayNs / 2e6, 0, 'f', 2)
            .arg(r->minDelayNs / 1e6, 0, 'f', 2)
            .arg(r->scatterNs / 1e6, 0, 'f', 2)
            .arg(r->skewPpm >= 0 ? "+" : "")
            .arg(r->skewPpm, 0, 'f', 1);
}

void HostClock::run()
{
    QUdpSocket socket;
    if (!socket.bind(QHostAddress(QHostAddress::AnyIPv4), 0) && !socket.bind()) {
        qWarning() << "StrmQt clock: no socket:" << socket.errorString();
        return;
    }
    quint32 sequence = 0;
    int answered = 0;
    bool warned = false;
    QHostAddress address;
    while (!m_Stopped) {
        sequence++;
        if (address.isNull()) {
            address = QHostAddress(m_Host);
            if (address.isNull()) {
                QHostInfo info = QHostInfo::fromName(m_Host);
                for (const QHostAddress& a : info.addresses()) {
                    if (a.protocol() == QAbstractSocket::IPv4Protocol) {
                        address = a;
                        break;
                    }
                }
            }
        }
        if (!address.isNull()) {
            qint64 t1 = nowNs();
            if (socket.writeDatagram(TimePacket::request(sequence, 0), address, m_Port) < 0) {
                if (!warned) {
                    qWarning() << "StrmQt clock" << m_Host << m_Port << ":" << socket.errorString();
                    warned = true;
                }
            } else {
                // Waits for the reply to `sequence`.
                qint64 deadline = t1 + kTimeoutMs * 1'000'000LL;
                for (qint64 now = nowNs(); now < deadline && !m_Stopped; now = nowNs()) {
                    if (!socket.hasPendingDatagrams() && !socket.waitForReadyRead(int((deadline - now) / 1'000'000) + 1)) {
                        continue;
                    }
                    QByteArray data(int(qMax<qint64>(0, socket.pendingDatagramSize())), '\0');
                    QHostAddress from;
                    quint16 fromPort = 0;
                    qint64 read = socket.readDatagram(data.data(), data.size(), &from, &fromPort);
                    qint64 t4 = nowNs();
                    // An ICMP "port unreachable" (nothing there yet) reads as an error: ask again later.
                    if (read < 0) {
                        break;
                    }
                    // Only the clock asked answers: anyone else's datagram is dropped,
                    // as a connected socket would.
                    if (fromPort != m_Port || !from.isEqual(address, QHostAddress::TolerantConversion)) {
                        continue;
                    }
                    auto reply = TimePacket::parse(data.left(int(read)));
                    if (reply && reply->isReply && reply->sequence == sequence) {
                        if (m_Estimate.add(t1, reply->t2, reply->t3, t4, reply->clockId)) {
                            answered++;
                        }
                        break;
                    }
                }
            }
        }
        std::unique_lock<std::mutex> lock(m_Mutex);
        m_Wake.wait_for(lock, std::chrono::milliseconds(answered < kBurst ? kBurstGapMs : kGapMs),
                        [this]() { return m_Stopped.load(); });
    }
}

}
