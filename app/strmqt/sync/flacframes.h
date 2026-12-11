#pragma once

// StrmQt fork: decodes single FLAC frames (RFC 9639 §9) as the StrmQt host
// sends them: one frame a block, with no "fLaC" marker and no STREAMINFO, so
// every frame header must name its own sample rate and bit depth. A port of
// Android's com.limelight.strmqt.FlacFrames (58811a9d), with the same
// contract: everything wrong is -1, never an exception or undefined
// behaviour; both checksums are verified before any sample is read; nothing
// is allocated per frame once the per-channel buffers have grown to the
// largest block seen. One instance is used from one thread.
//
// Everything a frame can hold is read: constant, verbatim, fixed (orders 0-4)
// and LPC (orders 1-32) subframes; Rice and Rice2 residuals, escaped
// partitions included; wasted bits; left/side, side/right and mid/side
// stereo; 1-8 channels; 8, 12, 16, 20 and 24 bits; block sizes to 65535; a
// frame or sample number of 1-7 bytes. 32-bit frames are refused.

#include <cstdint>
#include <vector>

namespace StrmQt {

class FlacFrames
{
public:
    static constexpr int kMaxBlock = 65535;
    static constexpr int kMaxChannels = 8;

    // Decodes the frame in frame[0, len) into out (room for outLen ints),
    // interleaved, as signed samples at the frame's own depth (bits()).
    // Returns the frames (samples per channel) decoded, or -1 if the frame is
    // not one this can decode or out cannot hold it; after a -1, out may have
    // been partly written and rate(), channels() and bits() are 0.
    int decode(const uint8_t* frame, int len, int32_t* out, int outLen);

    int bits() const { return m_Bits; }
    int channels() const { return m_Channels; }
    int rate() const { return m_Rate; }
    // The frame number, or with variable block sizes the first sample's number.
    int64_t number() const { return m_Number; }
    bool variableBlocks() const { return m_Variable; }

private:
    struct Bad
    {
    };

    int decodeOrThrow(const uint8_t* frame, int len, int32_t* out, int outLen);
    void decorrelate(int channelCode, int blockSize);
    void subframe(int32_t* s, int n, int depth);
    void fixed(int32_t* s, int n, int bps, int order);
    void lpc(int32_t* s, int n, int bps, int order);
    void residual(int32_t* s, int n, int order);
    int32_t readRice(int k);
    uint32_t readBits(int n);
    int32_t readSigned(int n);
    int readUnary();

    std::vector<int32_t> m_Chan[kMaxChannels];
    int32_t m_Coef[32] = {};
    const uint8_t* m_Buf = nullptr;
    int64_t m_Pos = 0; // the bit being read
    int64_t m_End = 0; // the first bit past the subframes (where the CRC-16 starts)
    int m_Rate = 0;
    int m_Channels = 0;
    int m_Bits = 0;
    int64_t m_Number = 0;
    bool m_Variable = false;
};

} // namespace StrmQt
