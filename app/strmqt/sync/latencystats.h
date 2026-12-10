#pragma once

#include <QMutex>
#include <QtGlobal>

#include <initializer_list>
#include <vector>

namespace StrmQt {

// Percentiles of a value (how late packets arrive) over the last few seconds,
// so a player can report how late it typically is rather than its worst
// moment. A ring of the latest samples, sized for 400 a second (a 5 ms audio
// packet is 200); a query sorts a copy, and is made about once a second.
// Thread-safe: add() runs on the audio thread, queries on the reporter's.
class LatencyStats
{
public:
    explicit LatencyStats(int windowS);

    // A new window, keeping the latest samples it has room for, in order.
    void setWindowS(int windowS);
    void add(qint64 localNs, qint64 valueNs);

    // The p (0..1) percentile of what was added in the last window; -1 if
    // nothing was.
    qint64 percentileNs(qint64 localNowNs, double p) const;
    // Several percentiles from one snapshot and one sort; each -1 if nothing
    // was added in the last window. The samples are copied under the lock and
    // sorted outside it, so add() never waits on a sort.
    std::vector<qint64> percentilesNs(qint64 localNowNs, std::initializer_list<double> ps) const;
    // p95 - p50: how much arrival times vary; 0 if empty.
    qint64 jitterNs(qint64 localNowNs) const;

private:
    std::vector<qint64> snapshot(qint64 localNowNs) const;

    mutable QMutex m_Lock;
    qint64 m_WindowNs;
    std::vector<qint64> m_At;
    std::vector<qint64> m_Value;
    int m_Next = 0;
    int m_Count = 0;
};

}
