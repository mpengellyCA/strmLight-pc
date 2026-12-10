#pragma once

#include <QHostAddress>

#include <atomic>
#include <thread>

namespace StrmQt {

// Answers time requests from other players while this one streams, exactly
// as the StrmQt host does (TimePacket), so two players can time each other:
// with each one's offset to the host, that closes a triangle whose sum shows
// how far the host's figures can be trusted.
//
// This player's clock is nowNs(). Its clockId is new every time the app
// starts; a player timing this one then simply starts its estimate over.
//
// Only this network is answered (isNearby), at most kMaxPerSenderPerSecond
// times a second per sender, and a reply is never larger than its request.
//
// A port of TimeResponder.java in StrmLight for Android.
class TimeResponder
{
public:
    static constexpr quint16 kPort = 8339;
    static constexpr int kMaxPerSenderPerSecond = 100;

    explicit TimeResponder(quint16 port = kPort);
    ~TimeResponder(); // stops

    TimeResponder(const TimeResponder&) = delete;
    TimeResponder& operator=(const TimeResponder&) = delete;

    // Listens and answers; false when it cannot listen on the port.
    bool start();
    // Stops answering and waits for the thread (at most a quarter second).
    void stop();
    // The port it listens on, once started (the one picked, for port 0).
    quint16 port() const { return m_BoundPort; }

    static qint64 clockId();
    // Loopback, link-local, RFC 1918 or a unique local IPv6 address.
    static bool isNearby(const QHostAddress& address);

private:
    const quint16 m_Port;
    std::atomic<quint16> m_BoundPort{0};
    std::atomic<bool> m_Stopped{false};
    std::thread m_Thread;
};

}
