#pragma once

// StrmQt fork: turns one block of the host's own sound (PCM, FLAC or Opus,
// normally 10 ms) into interleaved int32 samples at full scale (±2^31), and
// makes a concealment block for one that never came. A port of Android's
// com.limelight.strmqt.AudioDecoder (58811a9d): PCM and FLAC conceal by
// fading the last decoded frame to silence, Opus with libopus's own loss
// concealment. Channel order is FL FR, or FL FR LFE for 2.1.
//
// One decoder is used from one thread, the receiver's, which also destroys it.

#include <cstdint>
#include <memory>

namespace StrmQt {

class AudioDecoder
{
public:
    // The host's format numbers (AudioPacket's Format); 6-8 never come here.
    enum : int { kPcm16 = 1, kPcm24 = 2, kFlac16 = 3, kFlac24 = 4, kOpus = 5 };
    static constexpr int kMaxFrames = 5760; // 120 ms at 48 kHz

    virtual ~AudioDecoder() = default;

    // nullptr for channels other than 2 or 3, a rate of 0 or less, an unknown
    // format, or Opus at any rate but 48000.
    static std::unique_ptr<AudioDecoder> create(int format, int rate, int channels);

    // Decodes payload[0, len) into out (room for outLen ints). Returns the
    // frames decoded, or -1 if the payload is not one block of this decoder's
    // shape or out cannot hold it (out may then be partly written).
    virtual int decode(const uint8_t* payload, int len, int32_t* out, int outLen) = 0;
    // `frames` frames standing in for a block that never came. Returns
    // frames, 0 for 0, or -1 for a negative count or an out too small.
    virtual int conceal(int frames, int32_t* out, int outLen) = 0;

    // The source's depth: 16 or 24 (Opus: 16).
    int bits() const { return m_Bits; }
    int rate() const { return m_Rate; }
    int channels() const { return m_Channels; }

protected:
    AudioDecoder(int bits, int rate, int channels) : m_Bits(bits), m_Rate(rate), m_Channels(channels) {}

private:
    int m_Bits, m_Rate, m_Channels;
};

} // namespace StrmQt
