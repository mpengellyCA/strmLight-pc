#include "timeresponder.h"
#include "monotonic.h"
#include "timepacket.h"

#include <QDebug>
#include <QHash>
#include <QRandomGenerator>
#include <QUdpSocket>

#include <condition_variable>
#include <mutex>

namespace StrmQt {

TimeResponder::TimeResponder(quint16 port) : m_Port(port)
{
}

TimeResponder::~TimeResponder()
{
    stop();
}

qint64 TimeResponder::clockId()
{
    static const qint64 id = qint64(QRandomGenerator::system()->generate64());
    return id;
}

bool TimeResponder::isNearby(const QHostAddress& address)
{
    bool v4 = false;
    QHostAddress a(address.toIPv4Address(&v4));
    if (!v4) {
        a = address;
    }
    return a.isLoopback() || a.isLinkLocal() || a.isPrivateUse();
}

bool TimeResponder::start()
{
    if (m_Thread.joinable() || m_Stopped) {
        return false;
    }
    // The socket is bound here, so a port in use fails start(), and is moved
    // to the thread that answers on it.
    std::mutex mutex;
    std::condition_variable ready;
    int result = 0; // 0 waiting, 1 listening, -1 failed
    m_Thread = std::thread([this, &mutex, &ready, &result]() {
        QUdpSocket socket;
        bool ok = socket.bind(QHostAddress::Any, m_Port);
        if (!ok) {
            qWarning() << "StrmQt time answers: cannot listen on UDP" << m_Port << ":" << socket.errorString();
        }
        m_BoundPort = ok ? socket.localPort() : 0;
        {
            std::lock_guard<std::mutex> lock(mutex);
            result = ok ? 1 : -1;
        }
        ready.notify_all();
        if (!ok) {
            return;
        }
        struct Count
        {
            qint64 second = -1;
            int replies = 0;
        };
        QHash<QString, Count> perSender;
        while (!m_Stopped) {
            if (!socket.hasPendingDatagrams() && !socket.waitForReadyRead(250)) {
                continue;
            }
            QByteArray data(TimePacket::kSize + 1, '\0');
            QHostAddress sender;
            quint16 senderPort = 0;
            qint64 read = socket.readDatagram(data.data(), data.size(), &sender, &senderPort);
            qint64 t2 = nowNs();
            if (read < 0) {
                continue;
            }
            auto request = TimePacket::parse(data.left(int(read)));
            if (!request || request->isReply || !isNearby(sender)) {
                continue;
            }
            qint64 second = t2 / 1'000'000'000LL;
            QString key = sender.toString();
            if (perSender.size() > 256 && !perSender.contains(key)) {
                perSender.clear();
            }
            Count& count = perSender[key];
            if (count.second != second) {
                count.second = second;
                count.replies = 0;
            }
            if (count.replies++ >= kMaxPerSenderPerSecond) {
                continue;
            }
            socket.writeDatagram(TimePacket::reply(*request, t2, nowNs(), clockId()), sender, senderPort);
        }
    });
    std::unique_lock<std::mutex> lock(mutex);
    ready.wait(lock, [&]() { return result != 0; });
    if (result < 0) {
        m_Thread.join();
        return false;
    }
    return true;
}

void TimeResponder::stop()
{
    m_Stopped = true;
    if (m_Thread.joinable()) {
        m_Thread.join();
    }
}

}
