// StrmQt fork: the picture held to Play together's delay D.
#pragma once

#include <Limelight.h>
#include <SDL.h>

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "idrwait.h"

namespace StrmQt {
class SyncSession;
class VideoHold;
}

// Frames for the decoder at the times playing together asks for: a thread
// takes every frame from moonlight-common-c at once (its own queue holds 15,
// less than D) and keeps a copy; the decoder's thread is handed each one
// VideoHold::kLeadNs before it is due, and holds the decoded picture until it
// is. Kept by the session, so a decoder made again (a resize) carries on with
// the same frames. With no plan at D, frames go at once, as upstream.
class SyncVideoQueue
{
public:
    // The queue for the active Play together session, made on the first ask;
    // null when there is none.
    static std::shared_ptr<SyncVideoQueue> forActiveSession();
    // Stops the active session's queue: on the main thread, once the decoder
    // is destroyed and before LiStopConnection (as upstream's pull decoders).
    static void stopForActiveSession();

    explicit SyncVideoQueue(std::shared_ptr<StrmQt::VideoHold> hold);
    ~SyncVideoQueue(); // stops

    // In place of LiWaitForNextVideoFrame / LiPollNextVideoFrame /
    // LiCompleteVideoFrame, on the decoder's thread: one frame out at a time.
    // wait() waits at most 10 ms, so the decoder still sees when to quit.
    bool wait(PDECODE_UNIT* du);
    bool poll(PDECODE_UNIT* du);
    void complete(int drStatus);
    // Holds a decoded picture (its 90 kHz RTP pts) until it is due, or the
    // decoder is told to quit.
    void waitToShow(int64_t pts, SDL_atomic_t* quit);
    void stop();

private:
    struct Held
    {
        DECODE_UNIT du;
        std::vector<std::vector<char>> buffers;
        std::vector<LENTRY> entries;
        int64_t rtpNs;
        // When it was taken from common-c (nowNs).
        int64_t queuedNs;
    };

    void pull();
    bool next(PDECODE_UNIT* du, bool block);

    std::shared_ptr<StrmQt::VideoHold> m_Hold;
    std::thread m_Thread;
    std::mutex m_Lock;
    std::condition_variable m_Wake;
    std::deque<std::unique_ptr<Held>> m_Queue;
    std::unique_ptr<Held> m_Out;
    // After a frame could not be decoded, or some were dropped: frames are
    // let go until the next IDR frame.
    StrmQt::IdrWait m_IdrWait;
    // When frames began to wait for the picture's base (0: not waiting).
    int64_t m_BaseWaitSince = 0;
    bool m_Stopped = false;
};
