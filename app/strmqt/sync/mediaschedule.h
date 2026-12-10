#pragma once

#include "latencystats.h"

#include <QMutex>
#include <QtGlobal>

#include <atomic>
#include <initializer_list>
#include <optional>
#include <vector>

namespace StrmQt {

// When each audio sample or video frame of a stream is due, on the StrmQt
// host's clock, for players playing together, and how to get there. One for
// the audio, one for the video.
//
// Sunshine's timestamps start from an epoch of its own (audio counts
// milliseconds from 0; video's 90 kHz clock counts from when its capture
// started), so the host time of timestamp 0 (the base) is found from
// arrivals: host time of arrival minus timestamp is the base plus that
// packet's delay, so its least over the last kSlices slices of kSliceNs is
// the base plus the fastest delivery. A window rather than the least ever
// follows the sound card's clock drifting against the host's. The most over
// the same window is how late one can be, which a player must allow for.
//
// What is ts into the stream is due at base + ts + D on the host's clock, for
// the D the host gives every player (PlayTogether). Audio and video are due by
// the same D, so they keep the lip sync they had on the host.
class MediaSchedule
{
public:
    static constexpr qint64 kSliceNs = 2'000'000'000LL;
    static constexpr int kSlices = 5;
    // Arrivals before the base is believed: a quarter second of 5 ms
    // packets, a second of 60 fps.
    static constexpr int kMinArrivals = 50;
    // Closer than this is on time: a track's timestamp is not steadier.
    static constexpr qint64 kDeadbandNs = 1'000'000;
    // Off by this much or more, the error is taken out at once, not a frame
    // at a time.
    static constexpr qint64 kJumpNs = 20'000'000;
    // Under the jump, a frame skipped or repeated a packet per this much error
    // (up to the host's nudgeMaxFrames).
    static constexpr qint64 kNudgeStepNs = 2'500'000;

    // reportWindowS is how many seconds latePercentilesNs looks back over.
    // minArrivals: arrivals before the base is trusted (the sound's 50
    // packets are a quarter second; the picture's frames come slower).
    explicit MediaSchedule(int reportWindowS = 30, int minArrivals = kMinArrivals);

    int reportWindowS() const { return m_ReportWindowS.load(); }
    // A new report window, as the host's tunables change it; the samples it
    // covers are kept.
    void setReportWindowS(int windowS);

    // What the host stamped tsNs (its timestamp, in ns) arrived at
    // hostArrivalNs on the host's clock, localArrivalNs on this one's.
    void arrived(qint64 tsNs, qint64 hostArrivalNs, qint64 localArrivalNs);

    // Whether the window has moved past the stream's first moments, whose
    // arrivals come in a burst: until then lateNs is how late the start was.
    bool pastStart(qint64 localNowNs) const;
    // The host time of ts 0; empty until enough has arrived.
    std::optional<qint64> baseNs(qint64 localNowNs) const;
    // How much later than the fastest a packet arrived, over the window; 0
    // until known.
    qint64 lateNs(qint64 localNowNs) const;
    // The p (0..1) percentile of how much later than the fastest a packet
    // arrived, over the report window; 0 until known.
    qint64 latePercentileNs(qint64 localNowNs, double p) const;
    std::vector<qint64> latePercentilesNs(qint64 localNowNs, std::initializer_list<double> ps) const;
    // The median over the window's slices of each one's latest, so one very
    // late burst does not count. For video; 0 until known.
    qint64 typicalLateNs(qint64 localNowNs) const;

    // The host time audio `frame` frames into the packet of tsMs is due,
    // delayMs behind.
    static qint64 dueNs(qint64 baseNs, qint64 tsMs, int frame, int sampleRate, qint64 delayMs);
    // The ns of a video frame's 90 kHz RTP timestamp, unwrapped past 32 bits.
    static qint64 videoNs(qint64 unwrapped);
    // Before writing the next sample, which would play errorNs after it is
    // due (before, when negative): frames to skip (positive) or add
    // (negative). Errors under the jump go a few frames a packet (a frame per
    // kNudgeStepNs, at most maxNudge); large ones at once.
    static int correction(qint64 errorNs, int sampleRate, qint64 jumpNs = kJumpNs, int maxNudge = 1);

private:
    std::optional<qint64> baseLocked(qint64 localNowNs) const;
    bool inWindow(int i, qint64 now) const { return m_SliceId[i] > now - kSlices && m_SliceId[i] <= now; }

    mutable QMutex m_Lock;
    qint64 m_SliceId[kSlices];
    qint64 m_Least[kSlices] = {};
    qint64 m_Most[kSlices] = {};
    int m_Arrivals = 0;
    int m_MinArrivals;
    qint64 m_FirstArrivalNs = 0;

    LatencyStats m_ArrivalsQ;
    std::atomic<int> m_ReportWindowS;
};

}
