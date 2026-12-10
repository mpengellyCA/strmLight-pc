#pragma once

#include "clockestimate.h"

#include <QString>

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <thread>

namespace StrmQt {

// Another clock as this player sees it, kept up to date over UDP for as long
// as it runs: the StrmQt host's (StrmQt's TimeService, port 8339 by default),
// which players playing together line up on, or another player's
// (TimeResponder).
//
// A burst of exchanges first, so there is an estimate within a second, then
// kGapMs apart. t1 is read just before the request goes and t4 as soon as the
// reply is in, on a thread of its own, so the round trip holds as little of
// this player as possible. Replies to an earlier request are not taken for
// later ones: the sequence number must match. A host that does not answer, or
// is not there yet (a restart), is simply asked again: only stop() ends it.
//
// A port of HostClock.java in StrmLight for Android.
class HostClock
{
public:
    static constexpr int kBurst = 20;
    static constexpr int kBurstGapMs = 50;
    static constexpr int kGapMs = 250;
    static constexpr int kTimeoutMs = 200;

    HostClock(QString host, quint16 port);
    ~HostClock(); // stops

    HostClock(const HostClock&) = delete;
    HostClock& operator=(const HostClock&) = delete;

    void start();
    // Ends the exchanges and waits for the thread (at most one timeout).
    void stop();

    // The estimate so far; nothing until there are enough exchanges.
    std::optional<ClockEstimate::Result> estimate() const;
    // The id of the clock it follows, while it is known.
    std::optional<qint64> clockId() const;
    // The other clock now, while it is known.
    std::optional<qint64> hostNow() const;
    // One line for the performance overlay.
    QString describe() const;

private:
    void run();

    const QString m_Host;
    const quint16 m_Port;
    ClockEstimate m_Estimate;
    std::thread m_Thread;
    std::mutex m_Mutex;
    std::condition_variable m_Wake;
    std::atomic<bool> m_Stopped{false};
};

}
