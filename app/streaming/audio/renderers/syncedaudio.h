// StrmQt fork: Moonlight's sound played together with the TVs (StrmQt's
// Play together), through PipeWire, which says when sound is heard.
#pragma once

#include "renderer.h"

#include <memory>
#include <vector>

namespace StrmQt {
class AudioScheduler;
class PipeWireSink;
class SyncSession;
}

class SyncedAudioRenderer : public IAudioRenderer
{
public:
    explicit SyncedAudioRenderer(std::shared_ptr<StrmQt::SyncSession> sync);
    ~SyncedAudioRenderer() override;

    bool prepareForPlayback(const OPUS_MULTISTREAM_CONFIGURATION* opusConfig) override;
    void* getAudioBuffer(int* size) override;
    bool submitAudio(int bytesWritten) override;
    AudioFormat getAudioBufferFormat() override { return AudioFormat::Float32NE; }

private:
    std::shared_ptr<StrmQt::SyncSession> m_Sync;
    // The session's writer, which outlives this renderer (a rebuilt one
    // plays on at D).
    std::shared_ptr<StrmQt::AudioScheduler> m_Scheduler;
    std::unique_ptr<StrmQt::PipeWireSink> m_Sink;
    std::vector<float> m_Buffer;
    int m_Channels = 0;
};
