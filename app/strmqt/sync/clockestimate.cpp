#include "clockestimate.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <vector>

namespace StrmQt {

namespace {

// Java's Math.round: half rounds up, toward positive infinity.
qint64 roundHalfUp(double x)
{
    return qint64(std::floor(x + 0.5));
}

}

qint64 ClockEstimate::Result::at(qint64 local) const
{
    return local + offsetNs + roundHalfUp(double(local - reference) * skewPpm / 1e6);
}

qint64 ClockEstimate::Result::localAt(qint64 other) const
{
    // Skew is parts per million: a second pass leaves well under a nanosecond.
    qint64 local = other - offsetNs;
    local = other - offsetNs - roundHalfUp(double(local - reference) * skewPpm / 1e6);
    return other - offsetNs - roundHalfUp(double(local - reference) * skewPpm / 1e6);
}

bool ClockEstimate::add(qint64 t1, qint64 t2, qint64 t3, qint64 t4, qint64 otherClockId)
{
    qint64 roundTrip = (t4 - t1) - (t3 - t2);
    if (t4 < t1 || t3 < t2 || roundTrip < 0) {
        return false;
    }
    QMutexLocker lock(&m_Lock);
    if (m_Count > 0 && otherClockId != m_ClockId) {
        m_Count = 0;
        m_Next = 0;
    }
    m_ClockId = otherClockId;
    // Halved separately: the sum of two 63-bit differences can overflow.
    m_Local[size_t(m_Next)] = t1 / 2 + t4 / 2;
    m_Offset[size_t(m_Next)] = (t2 - t1) / 2 + (t3 - t4) / 2;
    m_Delay[size_t(m_Next)] = roundTrip;
    m_Next = (m_Next + 1) % kWindow;
    m_Count = std::min(m_Count + 1, kWindow);
    return true;
}

std::optional<qint64> ClockEstimate::clockId() const
{
    QMutexLocker lock(&m_Lock);
    return m_Count >= kMinSamples ? std::optional<qint64>(m_ClockId) : std::nullopt;
}

void ClockEstimate::clear()
{
    QMutexLocker lock(&m_Lock);
    m_Count = 0;
    m_Next = 0;
}

std::optional<ClockEstimate::Result> ClockEstimate::estimate() const
{
    QMutexLocker lock(&m_Lock);
    const int count = m_Count;
    if (count < kMinSamples) {
        return std::nullopt;
    }
    auto byDelay = [this](int a, int b) { return m_Delay[size_t(a)] < m_Delay[size_t(b)]; };
    // Oldest first, then the fastest of each slice, the fastest overall first.
    std::vector<int> chronological(static_cast<size_t>(count));
    int oldest = (m_Next - count + kWindow) % kWindow;
    for (int i = 0; i < count; i++) {
        chronological[size_t(i)] = (oldest + i) % kWindow;
    }
    int slices = std::min(kSlices, std::max(1, count / kMinBest));
    int wanted = std::min(count, std::max(kMinBest, int(roundHalfUp(count * kBestFraction))));
    std::vector<int> order;
    for (int slice = 0; slice < slices; slice++) {
        int from = slice * count / slices;
        int to = (slice + 1) * count / slices;
        std::vector<int> part(chronological.begin() + from, chronological.begin() + to);
        std::stable_sort(part.begin(), part.end(), byDelay);
        int take = std::max(1, int(roundHalfUp(double(wanted) * (to - from) / count)));
        for (int k = 0; k < std::min(take, int(part.size())); k++) {
            order.push_back(part[size_t(k)]);
        }
    }
    std::stable_sort(order.begin(), order.end(), byDelay);
    const int best = int(order.size());
    auto local = [&](int k) { return m_Local[size_t(order[size_t(k)])]; };
    auto offset = [&](int k) { return m_Offset[size_t(order[size_t(k)])]; };

    qint64 reference = LLONG_MIN;
    qint64 earliest = LLONG_MAX;
    for (int k = 0; k < best; k++) {
        reference = std::max(reference, local(k));
        earliest = std::min(earliest, local(k));
    }

    double slope = 0;
    double intercept;
    if (reference - earliest >= kMinSkewSpanNs) {
        // Least squares of offset against time, about the means.
        double meanX = 0;
        double meanY = 0;
        for (int k = 0; k < best; k++) {
            meanX += double(local(k) - reference);
            meanY += double(offset(k) - offset(0));
        }
        meanX /= best;
        meanY /= best;
        double sxy = 0;
        double sxx = 0;
        for (int k = 0; k < best; k++) {
            double x = double(local(k) - reference) - meanX;
            double y = double(offset(k) - offset(0)) - meanY;
            sxy += x * y;
            sxx += x * x;
        }
        slope = sxx > 0 ? sxy / sxx : 0;
        intercept = double(offset(0)) + meanY - slope * meanX;
    } else {
        std::vector<qint64> believed;
        for (int k = 0; k < best; k++) {
            believed.push_back(offset(k));
        }
        std::sort(believed.begin(), believed.end());
        intercept = double(believed[size_t(best / 2)]);
    }

    double squares = 0;
    for (int k = 0; k < best; k++) {
        double fitted = intercept + slope * double(local(k) - reference);
        double residual = double(offset(k)) - fitted;
        squares += residual * residual;
    }
    Result result;
    result.offsetNs = roundHalfUp(intercept);
    result.reference = reference;
    result.skewPpm = slope * 1e6;
    result.minDelayNs = m_Delay[size_t(order[0])];
    result.scatterNs = roundHalfUp(std::sqrt(squares / best));
    result.samples = count;
    return result;
}

}
