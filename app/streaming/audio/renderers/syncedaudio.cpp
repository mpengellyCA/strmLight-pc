// StrmQt fork: Moonlight's sound played together with the TVs.
#include "syncedaudio.h"

#include "audioscheduler.h"
#include "monotonic.h"
#include "pipewiresink.h"
#include "presentedtime.h"
#include "syncsession.h"

#include <Limelight.h>
#include <SDL.h>

SyncedAudioRenderer::SyncedAudioRenderer(std::shared_ptr<StrmQt::SyncSession> sync)
    : m_Sync(std::move(sync))
{
}

SyncedAudioRenderer::~SyncedAudioRenderer()
{
    // The writer lets the sink go (waiting for its turn in hand) before it is freed.
    if (m_Scheduler) {
        m_Scheduler->setSink(nullptr);
    }
}

bool SyncedAudioRenderer::prepareForPlayback(const OPUS_MULTISTREAM_CONFIGURATION* opusConfig)
{
    m_Channels = opusConfig->channelCount;
    m_Sink = std::make_unique<StrmQt::PipeWireSink>(opusConfig->sampleRate, opusConfig->channelCount,
                                                    opusConfig->samplesPerFrame);
    if (!m_Sink->open()) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, "StrmQt audio: PipeWire is not available");
        return false;
    }
    m_Scheduler = m_Sync->audioFor(opusConfig->sampleRate, opusConfig->channelCount, opusConfig->samplesPerFrame);
    if (!m_Scheduler) {
        return false;
    }
    m_Scheduler->setSink(m_Sink.get());
    m_Buffer.assign(static_cast<size_t>(opusConfig->samplesPerFrame * opusConfig->channelCount), 0.0f);
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "StrmQt audio: playing together through PipeWire (%d Hz, %d channels)",
                opusConfig->sampleRate, opusConfig->channelCount);
    return true;
}

void* SyncedAudioRenderer::getAudioBuffer(int* size)
{
    size_t floats = size_t(*size) / sizeof(float);
    if (floats > m_Buffer.size()) {
        m_Buffer.resize(floats);
    }
    return m_Buffer.data();
}

bool SyncedAudioRenderer::submitAudio(int bytesWritten)
{
    if (m_Sink->failed()) {
        return false;
    }
    int frames = bytesWritten / int(sizeof(float) * size_t(m_Channels));
    if (frames <= 0) {
        return true;
    }
    // Inside decodeAndPlaySample, on the decoder's thread: this packet's
    // timestamp (host ms since the stream's sound began) and when it arrived
    // (LiGetMicroseconds' clock; 0 for one concealed).
    uint32_t tsMs = 0;
    uint64_t receivedUs = 0;
    LiGetCurrentAudioSampleInfo(&tsMs, &receivedUs);
    qint64 arrivedNs = receivedUs != 0
            ? StrmQt::PresentedTime::onThisClock(qint64(receivedUs) * 1000, qint64(LiGetMicroseconds()) * 1000,
                                                 StrmQt::nowNs())
            : 0;
    m_Scheduler->arrived(m_Buffer.data(), frames, qint64(tsMs), arrivedNs);
    return true;
}
