#pragma once

#include <QMutex>
#include <QtGlobal>

#include <array>
#include <optional>

namespace StrmQt {

// Where another clock is relative to this one, from NTP exchanges with it
// (TimePacket): the host's for playing in step, or another player's for
// checking the host's figures around the triangle.
//
// Each exchange gives offset = ((t2 - t1) + (t3 - t4)) / 2, wrong by half the
// difference between the two directions' delays, and delay = (t4 - t1) -
// (t3 - t2). An exchange that waited in a queue is slow one way, so only the
// fastest kBestFraction of the window are believed. The two clocks also run
// at slightly different rates, tens of ppm, a few ms a minute: once the
// believed exchanges span kMinSkewSpanNs, a line is fitted through them and
// the offset is read off it at the time asked for, rather than an average
// that lags. The believed are the fastest of each of kSlices stretches of the
// window, not of the whole: a quiet spell would otherwise supply all of them,
// and a line through one spell says nothing about the rate.
//
// Times are nanoseconds: this side's on nowNs(), the other's on its own.
// Thread-safe.
class ClockEstimate
{
public:
    static constexpr int kWindow = 200;
    static constexpr double kBestFraction = 0.15;
    static constexpr int kMinBest = 3;
    static constexpr int kSlices = 8;
    // Exchanges needed before there is an estimate at all.
    static constexpr int kMinSamples = 8;
    // How far apart the believed exchanges must be before the rates are compared.
    static constexpr qint64 kMinSkewSpanNs = 20'000'000'000LL;

    // An estimate: the other clock is at(local) when this one reads local.
    struct Result
    {
        // Offset at `reference`, in ns: other = local + offset.
        qint64 offsetNs = 0;
        qint64 reference = 0;
        // How much faster the other clock runs, in parts per million.
        double skewPpm = 0;
        // The fastest round trip seen; half of it bounds the offset's error.
        qint64 minDelayNs = 0;
        // The believed exchanges' scatter about the fit, in ns.
        qint64 scatterNs = 0;
        int samples = 0;

        // The other clock's reading when this one reads `local`.
        qint64 at(qint64 local) const;
        // This clock's reading when the other one reads `other`: the inverse of at().
        qint64 localAt(qint64 other) const;
    };

    // Adds one exchange. A changed clockId means the other clock started
    // over: what was known is dropped, and the exchange begins the new
    // window. False when the exchange makes no sense and was not kept.
    bool add(qint64 t1, qint64 t2, qint64 t3, qint64 t4, qint64 otherClockId);

    // The other clock's id, once there is an estimate of it.
    std::optional<qint64> clockId() const;

    void clear();

    // The current estimate; nothing before kMinSamples exchanges.
    std::optional<Result> estimate() const;

private:
    mutable QMutex m_Lock;
    std::array<qint64, kWindow> m_Local{};
    std::array<qint64, kWindow> m_Offset{};
    std::array<qint64, kWindow> m_Delay{};
    int m_Count = 0;
    int m_Next = 0;
    qint64 m_ClockId = 0;
};

}
