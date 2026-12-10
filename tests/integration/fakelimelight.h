// StrmQt fork: moonlight-common-c's calls that the synced renderer and the
// video queue make, played by the test: the stream's frames and the current
// sound packet's timestamps come from here, not from a host.
#pragma once

#include <QByteArray>

#include <cstdint>

namespace FakeLimelight {

void reset();
// The sound packet being decoded now (LiGetCurrentAudioSampleInfo).
void setAudioSample(uint32_t tsMs, uint64_t receivedUs);
// A frame for LiWaitForNextVideoFrame; frameType is FRAME_TYPE_PFRAME or _IDR.
void pushFrame(uint32_t rtp90k, int frameNumber, int frameType, uint64_t receivedUs, const QByteArray& data);
int idrRequests();
int completed();
int framesWaiting();

}
