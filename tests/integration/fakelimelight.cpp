#include "fakelimelight.h"

#include <Limelight.h>

#include <condition_variable>
#include <ctime>
#include <deque>
#include <memory>
#include <mutex>
#include <vector>

namespace {

struct Frame
{
    DECODE_UNIT du;
    LENTRY entry;
    QByteArray data;
};

std::mutex s_Lock;
std::condition_variable s_Wake;
std::deque<std::unique_ptr<Frame>> s_Frames;
std::vector<std::unique_ptr<Frame>> s_Out;
bool s_WakeFlag = false; // one waiter woken, as common-c's
int s_Idr = 0;
int s_Completed = 0;
uint32_t s_TsMs = 0;
uint64_t s_ReceivedUs = 0;

bool take(VIDEO_FRAME_HANDLE* handle, PDECODE_UNIT* du, bool block)
{
    std::unique_lock<std::mutex> lock(s_Lock);
    if (block) {
        s_Wake.wait(lock, [] { return s_WakeFlag || !s_Frames.empty(); });
    }
    if (s_WakeFlag) {
        s_WakeFlag = false;
        return false;
    }
    if (s_Frames.empty()) {
        return false;
    }
    std::unique_ptr<Frame> f = std::move(s_Frames.front());
    s_Frames.pop_front();
    *du = &f->du;
    *handle = f.get();
    s_Out.push_back(std::move(f));
    return true;
}

}

namespace FakeLimelight {

void reset()
{
    std::lock_guard<std::mutex> lock(s_Lock);
    s_Frames.clear();
    s_Out.clear();
    s_WakeFlag = false;
    s_Idr = 0;
    s_Completed = 0;
    s_TsMs = 0;
    s_ReceivedUs = 0;
}

void setAudioSample(uint32_t tsMs, uint64_t receivedUs)
{
    std::lock_guard<std::mutex> lock(s_Lock);
    s_TsMs = tsMs;
    s_ReceivedUs = receivedUs;
}

void pushFrame(uint32_t rtp90k, int frameNumber, int frameType, uint64_t receivedUs, const QByteArray& data)
{
    auto f = std::make_unique<Frame>();
    f->data = data;
    memset(&f->du, 0, sizeof(f->du));
    memset(&f->entry, 0, sizeof(f->entry));
    f->entry.data = f->data.data();
    f->entry.length = int(f->data.size());
    f->entry.bufferType = BUFFER_TYPE_PICDATA;
    f->du.frameNumber = frameNumber;
    f->du.frameType = frameType;
    f->du.rtpTimestamp = rtp90k;
    f->du.receiveTimeUs = receivedUs;
    f->du.fullLength = int(f->data.size());
    f->du.bufferList = &f->entry;
    {
        std::lock_guard<std::mutex> lock(s_Lock);
        s_Frames.push_back(std::move(f));
    }
    s_Wake.notify_all();
}

int idrRequests()
{
    std::lock_guard<std::mutex> lock(s_Lock);
    return s_Idr;
}

int completed()
{
    std::lock_guard<std::mutex> lock(s_Lock);
    return s_Completed;
}

int framesWaiting()
{
    std::lock_guard<std::mutex> lock(s_Lock);
    return int(s_Frames.size());
}

}

extern "C" {

uint64_t LiGetMicroseconds(void)
{
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
    return uint64_t(ts.tv_sec) * 1000000ULL + uint64_t(ts.tv_nsec) / 1000ULL;
}

void LiGetCurrentAudioSampleInfo(uint32_t* rtpTimestamp, uint64_t* receiveTimeUs)
{
    std::lock_guard<std::mutex> lock(s_Lock);
    *rtpTimestamp = s_TsMs;
    *receiveTimeUs = s_ReceivedUs;
}

bool LiWaitForNextVideoFrame(VIDEO_FRAME_HANDLE* frameHandle, PDECODE_UNIT* decodeUnit)
{
    return take(frameHandle, decodeUnit, true);
}

bool LiPollNextVideoFrame(VIDEO_FRAME_HANDLE* frameHandle, PDECODE_UNIT* decodeUnit)
{
    return take(frameHandle, decodeUnit, false);
}

void LiWakeWaitForVideoFrame(void)
{
    {
        std::lock_guard<std::mutex> lock(s_Lock);
        s_WakeFlag = true;
    }
    s_Wake.notify_all();
}

void LiCompleteVideoFrame(VIDEO_FRAME_HANDLE handle, int)
{
    std::lock_guard<std::mutex> lock(s_Lock);
    s_Completed++;
    for (auto it = s_Out.begin(); it != s_Out.end(); ++it) {
        if (it->get() == handle) {
            s_Out.erase(it);
            break;
        }
    }
}

void LiRequestIdrFrame(void)
{
    std::lock_guard<std::mutex> lock(s_Lock);
    s_Idr++;
}

}
