#include "latencystats.h"

#include <algorithm>
#include <cmath>

namespace StrmQt {

namespace {

constexpr int kPerSecond = 400;

}

LatencyStats::LatencyStats(int windowS)
    : m_WindowNs(qint64(std::max(1, windowS)) * 1'000'000'000LL),
      m_At(size_t(std::max(1, windowS)) * kPerSecond),
      m_Value(size_t(std::max(1, windowS)) * kPerSecond)
{
}

void LatencyStats::setWindowS(int windowS)
{
    QMutexLocker lock(&m_Lock);
    int size = std::max(1, windowS) * kPerSecond;
    m_WindowNs = qint64(std::max(1, windowS)) * 1'000'000'000LL;
    int length = int(m_At.size());
    if (size == length) {
        return;
    }
    int keep = std::min(m_Count, size);
    std::vector<qint64> at(size_t(size), 0);
    std::vector<qint64> value(size_t(size), 0);
    // The oldest of those kept is `keep` before next, round the ring.
    for (int i = 0; i < keep; i++) {
        int from = ((m_Next - keep + i) % length + length) % length;
        at[size_t(i)] = m_At[size_t(from)];
        value[size_t(i)] = m_Value[size_t(from)];
    }
    m_At.swap(at);
    m_Value.swap(value);
    m_Count = keep;
    m_Next = keep % size;
}

void LatencyStats::add(qint64 localNs, qint64 valueNs)
{
    QMutexLocker lock(&m_Lock);
    m_At[size_t(m_Next)] = localNs;
    m_Value[size_t(m_Next)] = valueNs;
    m_Next = (m_Next + 1) % int(m_At.size());
    if (m_Count < int(m_At.size())) {
        m_Count++;
    }
}

qint64 LatencyStats::percentileNs(qint64 localNowNs, double p) const
{
    return percentilesNs(localNowNs, {p})[0];
}

std::vector<qint64> LatencyStats::percentilesNs(qint64 localNowNs, std::initializer_list<double> ps) const
{
    std::vector<qint64> v = snapshot(localNowNs);
    std::vector<qint64> out;
    out.reserve(ps.size());
    if (v.empty()) {
        out.assign(ps.size(), -1);
        return out;
    }
    std::sort(v.begin(), v.end());
    int n = int(v.size());
    for (double p : ps) {
        int rank = int(std::ceil(p * n)) - 1;
        out.push_back(v[size_t(std::clamp(rank, 0, n - 1))]);
    }
    return out;
}

std::vector<qint64> LatencyStats::snapshot(qint64 localNowNs) const
{
    QMutexLocker lock(&m_Lock);
    std::vector<qint64> v;
    v.reserve(size_t(m_Count));
    for (int i = 0; i < m_Count; i++) {
        if (localNowNs - m_At[size_t(i)] <= m_WindowNs) {
            v.push_back(m_Value[size_t(i)]);
        }
    }
    return v;
}

qint64 LatencyStats::jitterNs(qint64 localNowNs) const
{
    std::vector<qint64> p = percentilesNs(localNowNs, {0.50, 0.95});
    return p[0] < 0 ? 0 : p[1] - p[0];
}

}
