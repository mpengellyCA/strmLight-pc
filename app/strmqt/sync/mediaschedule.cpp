#include "mediaschedule.h"

#include <QMutexLocker>

#include <algorithm>
#include <limits>

namespace StrmQt {

namespace {

qint64 floorDiv(qint64 a, qint64 b)
{
    qint64 q = a / b;
    return (a % b != 0 && ((a < 0) != (b < 0))) ? q - 1 : q;
}

}

MediaSchedule::MediaSchedule(int reportWindowS, int minArrivals)
    : m_MinArrivals(std::max(1, minArrivals)), m_ArrivalsQ(reportWindowS), m_ReportWindowS(reportWindowS)
{
    std::fill(std::begin(m_SliceId), std::end(m_SliceId), std::numeric_limits<qint64>::min());
}

void MediaSchedule::setReportWindowS(int windowS)
{
    if (windowS == m_ReportWindowS.load()) {
        return;
    }
    m_ReportWindowS = windowS;
    m_ArrivalsQ.setWindowS(windowS);
}

void MediaSchedule::arrived(qint64 tsNs, qint64 hostArrivalNs, qint64 localArrivalNs)
{
    QMutexLocker lock(&m_Lock);
    qint64 q = hostArrivalNs - tsNs;
    qint64 id = floorDiv(localArrivalNs, kSliceNs);
    int i = int(id - floorDiv(id, kSlices) * kSlices);
    if (m_SliceId[i] != id) {
        m_SliceId[i] = id;
        m_Least[i] = q;
        m_Most[i] = q;
    }
    else {
        m_Least[i] = std::min(m_Least[i], q);
        m_Most[i] = std::max(m_Most[i], q);
    }
    if (m_Arrivals++ == 0) {
        m_FirstArrivalNs = localArrivalNs;
    }
    // Lateness is q less the base as it was at arrival, so a later fast
    // packet or clock drift does not shift older samples; before the base is
    // believed there is none to take off, and the sample is skipped.
    std::optional<qint64> base = baseLocked(localArrivalNs);
    if (base) {
        m_ArrivalsQ.add(localArrivalNs, std::max<qint64>(0, q - *base));
    }
}

bool MediaSchedule::pastStart(qint64 localNowNs) const
{
    QMutexLocker lock(&m_Lock);
    return m_Arrivals > 0 && localNowNs - m_FirstArrivalNs >= kSlices * kSliceNs;
}

std::optional<qint64> MediaSchedule::baseNs(qint64 localNowNs) const
{
    QMutexLocker lock(&m_Lock);
    return baseLocked(localNowNs);
}

std::optional<qint64> MediaSchedule::baseLocked(qint64 localNowNs) const
{
    if (m_Arrivals < m_MinArrivals) {
        return std::nullopt;
    }
    qint64 now = floorDiv(localNowNs, kSliceNs);
    std::optional<qint64> base;
    for (int i = 0; i < kSlices; i++) {
        if (inWindow(i, now)) {
            base = base ? std::min(*base, m_Least[i]) : m_Least[i];
        }
    }
    return base;
}

qint64 MediaSchedule::lateNs(qint64 localNowNs) const
{
    QMutexLocker lock(&m_Lock);
    std::optional<qint64> base = baseLocked(localNowNs);
    if (!base) {
        return 0;
    }
    qint64 now = floorDiv(localNowNs, kSliceNs);
    qint64 late = 0;
    for (int i = 0; i < kSlices; i++) {
        if (inWindow(i, now)) {
            late = std::max(late, m_Most[i] - *base);
        }
    }
    return late;
}

qint64 MediaSchedule::latePercentileNs(qint64 localNowNs, double p) const
{
    return latePercentilesNs(localNowNs, {p})[0];
}

std::vector<qint64> MediaSchedule::latePercentilesNs(qint64 localNowNs, std::initializer_list<double> ps) const
{
    std::vector<qint64> out = m_ArrivalsQ.percentilesNs(localNowNs, ps);
    for (qint64& v : out) {
        v = std::max<qint64>(0, v);
    }
    return out;
}

qint64 MediaSchedule::typicalLateNs(qint64 localNowNs) const
{
    QMutexLocker lock(&m_Lock);
    std::optional<qint64> base = baseLocked(localNowNs);
    if (!base) {
        return 0;
    }
    qint64 now = floorDiv(localNowNs, kSliceNs);
    qint64 lates[kSlices];
    int n = 0;
    for (int i = 0; i < kSlices; i++) {
        if (inWindow(i, now)) {
            lates[n++] = m_Most[i] - *base;
        }
    }
    if (n == 0) {
        return 0;
    }
    std::sort(lates, lates + n);
    return lates[n / 2];
}

qint64 MediaSchedule::dueNs(qint64 baseNs, qint64 tsMs, int frame, int sampleRate, qint64 delayMs)
{
    return baseNs + (tsMs + delayMs) * 1'000'000LL + qint64(frame) * 1'000'000'000LL / sampleRate;
}

qint64 MediaSchedule::videoNs(qint64 unwrapped)
{
    return unwrapped * 1'000'000LL / 90;
}

int MediaSchedule::correction(qint64 errorNs, int sampleRate, qint64 jumpNs, int maxNudge)
{
    // Called once a packet, with the error smoothed over packets for the
    // small corrections; see AudioScheduler.
    qint64 abs = errorNs < 0 ? -errorNs : errorNs;
    if (abs < kDeadbandNs) {
        return 0;
    }
    if (abs < std::max(jumpNs, 2 * kDeadbandNs)) {
        // A frame per kNudgeStepNs begun: 2 ms is 1, 3 ms is 2, 10 ms is 4.
        qint64 frames = std::min<qint64>(std::max(1, maxNudge), 1 + abs / kNudgeStepNs);
        return int(errorNs > 0 ? frames : -frames);
    }
    return int(errorNs * sampleRate / 1'000'000'000LL);
}

}
