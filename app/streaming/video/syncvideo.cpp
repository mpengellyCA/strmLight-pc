// StrmQt fork: the picture held to Play together's delay D.
#include "syncvideo.h"

#include "monotonic.h"
#include "presentedtime.h"
#include "syncsession.h"
#include "videohold.h"

#include <chrono>
#include <map>

namespace {

std::mutex s_QueuesLock;
std::map<const StrmQt::SyncSession*, std::shared_ptr<SyncVideoQueue>> s_Queues;

qint64 receivedNs(uint64_t receiveTimeUs)
{
    if (receiveTimeUs == 0) {
        return 0;
    }
    return StrmQt::PresentedTime::onThisClock(qint64(receiveTimeUs) * 1000, qint64(LiGetMicroseconds()) * 1000,
                                              StrmQt::nowNs());
}

// Takes the session's queue out of the map and stops it.
void release(const StrmQt::SyncSession* key)
{
    std::shared_ptr<SyncVideoQueue> stopping;
    {
        std::lock_guard<std::mutex> lock(s_QueuesLock);
        auto it = s_Queues.find(key);
        if (it != s_Queues.end()) {
            stopping = it->second;
            s_Queues.erase(it);
        }
    }
    if (stopping) {
        stopping->stop();
    }
}

}

std::shared_ptr<SyncVideoQueue> SyncVideoQueue::forActiveSession()
{
    std::shared_ptr<StrmQt::SyncSession> session = StrmQt::SyncSession::active();
    if (!session) {
        return nullptr;
    }
    std::lock_guard<std::mutex> lock(s_QueuesLock);
    auto found = s_Queues.find(session.get());
    if (found != s_Queues.end()) {
        return found->second;
    }
    auto queue = std::make_shared<SyncVideoQueue>(session->video());
    const StrmQt::SyncSession* key = session.get();
    s_Queues[key] = queue;
    session->onStop([key]() { release(key); });
    return queue;
}

void SyncVideoQueue::stopForActiveSession()
{
    if (std::shared_ptr<StrmQt::SyncSession> session = StrmQt::SyncSession::active()) {
        release(session.get());
    }
}

SyncVideoQueue::SyncVideoQueue(std::shared_ptr<StrmQt::VideoHold> hold) : m_Hold(std::move(hold))
{
    m_Thread = std::thread([this]() { pull(); });
}

SyncVideoQueue::~SyncVideoQueue()
{
    stop();
}

void SyncVideoQueue::stop()
{
    {
        std::lock_guard<std::mutex> lock(m_Lock);
        m_Stopped = true;
    }
    m_Wake.notify_all();
    // Wakes the pull thread from LiWaitForNextVideoFrame.
    LiWakeWaitForVideoFrame();
    if (m_Thread.joinable() && m_Thread.get_id() != std::this_thread::get_id()) {
        m_Thread.join();
    }
}

void SyncVideoQueue::pull()
{
    for (;;) {
        {
            std::lock_guard<std::mutex> lock(m_Lock);
            if (m_Stopped) {
                return;
            }
        }
        VIDEO_FRAME_HANDLE handle;
        PDECODE_UNIT du;
        if (!LiWaitForNextVideoFrame(&handle, &du)) {
            std::lock_guard<std::mutex> lock(m_Lock);
            if (m_Stopped) {
                return;
            }
            continue;
        }
        auto held = std::make_unique<Held>();
        held->du = *du;
        for (PLENTRY entry = du->bufferList; entry; entry = entry->next) {
            held->buffers.emplace_back(entry->data, entry->data + entry->length);
            LENTRY copy;
            copy.next = nullptr;
            copy.data = nullptr;
            copy.length = entry->length;
            copy.bufferType = entry->bufferType;
            held->entries.push_back(copy);
        }
        for (size_t i = 0; i < held->entries.size(); i++) {
            held->entries[i].data = held->buffers[i].data();
            held->entries[i].next = i + 1 < held->entries.size() ? &held->entries[i + 1] : nullptr;
        }
        held->du.bufferList = held->entries.empty() ? nullptr : &held->entries[0];
        held->rtpNs = m_Hold->arrived(du->rtpTimestamp, du->frameNumber, receivedNs(du->receiveTimeUs));
        held->queuedNs = StrmQt::nowNs();
        LiCompleteVideoFrame(handle, DR_OK);

        bool askIdr = false;
        {
            std::lock_guard<std::mutex> lock(m_Lock);
            if (int(m_Queue.size()) >= StrmQt::VideoHold::kQueue) {
                // More than any D waits: start afresh from the next IDR frame.
                m_Queue.clear();
                askIdr = m_IdrWait.needIdr();
            }
            if (m_IdrWait.admit(held->du.frameType == FRAME_TYPE_IDR)) {
                m_Queue.push_back(std::move(held));
            }
        }
        if (askIdr) {
            LiRequestIdrFrame();
        }
        m_Wake.notify_all();
    }
}

bool SyncVideoQueue::next(PDECODE_UNIT* du, bool block)
{
    std::unique_lock<std::mutex> lock(m_Lock);
    auto giveUpAt = std::chrono::steady_clock::now() + std::chrono::milliseconds(block ? 10 : 0);
    for (;;) {
        if (m_Stopped) {
            return false;
        }
        qint64 now = StrmQt::nowNs();
        m_Hold->report(now);
        qint64 waitNs = -1;
        if (!m_Queue.empty()) {
            const Held& front = *m_Queue.front();
            std::optional<qint64> due = m_Hold->dueNs(front.rtpNs, now);
            qint64 release = now;
            if (due && m_Hold->releaseQueued(front.rtpNs, m_Queue.back()->rtpNs, now)) {
                // A switch of the host's to instant: the queue goes at once.
                due.reset();
            }
            if (due) {
                release = StrmQt::VideoHold::releaseAtNs(*due);
            }
            else if (m_Hold->waitsForBase(now)) {
                // The sound is at D and the picture's base not yet known:
                // held, not shown ahead of the sound; looked at again as
                // frames come (each one wakes this). A second from when the
                // waiting began, and no longer: after it, at once, as with no
                // plan (frames with no arrival time never give a base).
                if (m_BaseWaitSince == 0) {
                    m_BaseWaitSince = front.queuedNs;
                }
                if (now - m_BaseWaitSince < StrmQt::VideoHold::kBaseWaitNs) {
                    release = m_BaseWaitSince + StrmQt::VideoHold::kBaseWaitNs;
                }
            }
            else {
                m_BaseWaitSince = 0;
            }
            if (release <= now) {
                m_Out = std::move(m_Queue.front());
                m_Queue.pop_front();
                *du = &m_Out->du;
                return true;
            }
            waitNs = release - now;
        }
        auto nowSteady = std::chrono::steady_clock::now();
        if (nowSteady >= giveUpAt) {
            return false;
        }
        auto until = giveUpAt;
        if (waitNs >= 0) {
            until = std::min(until, nowSteady + std::chrono::nanoseconds(waitNs));
        }
        m_Wake.wait_until(lock, until);
    }
}

bool SyncVideoQueue::wait(PDECODE_UNIT* du)
{
    return next(du, true);
}

bool SyncVideoQueue::poll(PDECODE_UNIT* du)
{
    return next(du, false);
}

void SyncVideoQueue::complete(int drStatus)
{
    bool askIdr = false;
    {
        std::lock_guard<std::mutex> lock(m_Lock);
        m_Out.reset();
        if (drStatus == DR_NEED_IDR) {
            // What is held refers to what could not be decoded: let go, and
            // the IDR frame asked for once (as common-c's own queue does).
            m_Queue.clear();
            askIdr = m_IdrWait.needIdr();
        }
    }
    if (askIdr) {
        LiRequestIdrFrame();
    }
}

void SyncVideoQueue::waitToShow(int64_t pts, SDL_atomic_t* quit)
{
    qint64 now = StrmQt::nowNs();
    std::optional<qint64> due = m_Hold->dueNs(m_Hold->rtpNsNear(uint32_t(pts)), now);
    if (!due) {
        return;
    }
    // Never longer than the lead and a little: a picture is not held for good.
    qint64 until = std::min(*due, now + StrmQt::VideoHold::kLeadNs + 50'000'000LL);
    while (!SDL_AtomicGet(quit)) {
        qint64 left = until - StrmQt::nowNs();
        if (left <= 0) {
            return;
        }
        std::this_thread::sleep_for(std::chrono::nanoseconds(std::min<qint64>(left, 2'000'000)));
    }
}
