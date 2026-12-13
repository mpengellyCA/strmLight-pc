#pragma once

#include "capturehelpers.h"
#include "strmqtaudio.h"

#include <QString>

#include <atomic>
#include <deque>
#include <functional>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <vector>

namespace StrmQt {

// The StrmQt host's own sound on its way from the receiver (StrmQtAudio, on
// its thread) to the audio writer (AudioScheduler): a queue of blocks as
// float, how late they came after their capture, the delay the writer plays
// at (which the receiver conceals and asks again by), and whether the
// host's sound is playing. A port of the PCM half of Android's StrmQtSource
// (58811a9d); the PC asks for stereo 48 kHz only (Can::pc()), which every
// sink plays, so there is no refused track to ask again for.
class HostSound : public audio::StrmQtAudio::Sink
{
public:
    // Four seconds of 10 ms blocks.
    static constexpr int kQueue = 400;
    // As soon as it can, at most this much capture waits behind the newest block.
    static constexpr qint64 kAsapPendingNs = 40'000'000LL;

    struct Block
    {
        qint64 captureNs = 0;
        int rate = 0;
        int channels = 0;
        std::vector<float> pcm; // interleaved, ±1
        int frames() const { return channels > 0 ? int(pcm.size()) / channels : 0; }
    };

    // What the receiver says; a test gives its own.
    struct Receiver
    {
        std::function<bool()> playing;
        std::function<bool()> starting;
        std::function<QString()> status;
        // How many sessions it has taken up (StrmQtAudio::sessions()): the
        // counts here are each session's.
        std::function<int()> sessions;
    };

    // localNs: this computer's monotonic clock, for the lateness window.
    HostSound(std::function<qint64()> localNs, int reportWindowS);

    // The receiver that feeds this; null for none.
    void setAudio(audio::StrmQtAudio* audio);
    void setReceiver(Receiver receiver);

    // A block came within the last 2 s.
    bool playing() const;
    // The receiver has neither played nor fallen back yet: a joiner waits for it.
    bool starting() const;
    QString status() const;
    // The overlay's line of this session's counts: blocks lost (concealed),
    // discarded while it joined, and dropped past due by the writer.
    static QString countsLine(int lost, int discarded, int pastDue);

    // Blocks are queued only while a writer takes them; off clears the
    // queue and the delay.
    void setAccepting(bool on);

    // The receiver's thread.
    void block(qint64 captureHostNs, const int32_t* pcm, int frames, int rate, int channels, int bits,
               qint64 arrivalHostNs) override;
    void lost(qint64 captureHostNs, int frames) override;
    // Concealed or only counted while the writer was settling: a join's,
    // counted apart from what was lost.
    void joinDiscarded(qint64 captureHostNs, int frames) override;
    bool settling() override;

    // How far behind capture the writer plays (0: as soon as it can); any thread.
    qint64 delayNs() const { return m_DelayNs.load(); }
    void setDelayNs(qint64 ns) { m_DelayNs = std::max<qint64>(0, ns); }

    // The writer's.
    std::unique_ptr<Block> poll();
    // Writer: the capture time of the block poll() gives next, kNoCapture for none.
    qint64 peekCaptureNs() const;
    // Writer: the capture time of the newest block queued; kNoCapture before
    // any, after clear(), and in a new session.
    qint64 newestCaptureNs() const { return m_NewestCaptureNs.load(); }
    // Writer: the blocks captured before captureNs let go (a cut to that
    // mark); how many.
    int dropBefore(qint64 captureNs);
    void clear();
    int size() const;
    int lostBlocks() const { return m_LostBlocks.load(); }
    // Blocks of this session concealed or only counted while the writer was
    // settling, not lost.
    int joinDiscards() const { return m_JoinDiscards.load(); }
    // The writer: whether the receiver has taken up a session since it last
    // asked, so the counts it keeps of the host's sound (past due, jumps) are
    // each session's, as lostBlocks() is.
    bool takeNewSession();
    // The writer: it is settling onto D (as soon as it can while it joins, or
    // easing onto the line), or not.
    void setSettling(bool on) { m_Settling = on; }
    void setReportWindowS(int windowS) { m_Lateness.setReportWindowS(windowS); }
    bool lateKnown() const { return m_Lateness.lateKnown(); }
    std::vector<qint64> latePercentilesNs(qint64 localNowNs, std::initializer_list<double> ps) const
    {
        return m_Lateness.latePercentilesNs(localNowNs, ps);
    }
    // Whether this block does not follow on from the one taken before it (a
    // resync); it is the one before the next.
    bool step(qint64 captureNs, int frames, int rate);
    // The next block follows nothing (a switch of source).
    void forgetPrevious() { m_PrevCaptureNs = CaptureSchedule::kNoCapture; }
    // As soon as it can: what waits more than 40 ms of capture behind the newest block goes.
    void dropStale();

private:
    std::function<qint64()> m_LocalNs;
    CaptureLateness m_Lateness;

    mutable std::mutex m_Lock;
    std::deque<std::unique_ptr<Block>> m_Queue;
    Receiver m_Receiver;
    qint64 m_QueueFullSaidAt = 0;
    bool m_QueueFullSaid = false;

    std::atomic<bool> m_Accepting{false};
    std::atomic<qint64> m_DelayNs{0};
    std::atomic<qint64> m_NewestCaptureNs{CaptureSchedule::kNoCapture};
    std::atomic<int> m_LostBlocks{0};
    std::atomic<int> m_JoinDiscards{0};
    std::atomic<bool> m_Settling{false};
    // The receiver thread's: the session lostBlocks and joinDiscards count.
    int m_CountedSession = 0;
    // The writer's: the session it last saw (takeNewSession).
    int m_WriterSession = 0;
    int sessions() const;
    void countSession();

    // The writer's.
    qint64 m_PrevCaptureNs = CaptureSchedule::kNoCapture;
    int m_PrevFrames = 0;
    int m_PrevRate = 1;
};

}
