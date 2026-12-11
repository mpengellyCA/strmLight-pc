#include "audiodecoder.h"

#include "flacframes.h"

#include <opus_multistream.h>

#include <vector>

namespace StrmQt {

namespace {

// A sample at `bits` scaled to full scale, without shifting a negative value.
inline int32_t scaled(int32_t v, int bits)
{
    return int32_t(uint32_t(v) << (32 - bits));
}

// Concealment for PCM and FLAC: from the last decoded frame down to silence,
// never growing and never crossing zero, ending on 0. A second one, or one
// before anything was decoded, is all zeros.
class Fade
{
public:
    explicit Fade(int channels) : m_Last(size_t(channels), 0) {}

    void decoded(const int32_t* out, int frames)
    {
        if (frames <= 0) {
            return;
        }
        const size_t ch = m_Last.size();
        for (size_t c = 0; c < ch; c++) {
            m_Last[c] = out[size_t(frames - 1) * ch + c];
        }
    }

    int conceal(int frames, int32_t* out, int outLen)
    {
        const int ch = int(m_Last.size());
        if (frames < 0 || out == nullptr || int64_t(outLen) < int64_t(frames) * ch) {
            return -1;
        }
        if (frames == 0) {
            return 0;
        }
        for (int c = 0; c < ch; c++) {
            const int64_t last = m_Last[size_t(c)];
            for (int i = 0; i < frames; i++) {
                out[i * ch + c] = int32_t(last * (frames - 1 - i) / frames); // truncates toward zero
            }
            m_Last[size_t(c)] = 0;
        }
        return frames;
    }

private:
    std::vector<int32_t> m_Last;
};

class PcmDecoder : public AudioDecoder
{
public:
    PcmDecoder(int bits, int rate, int channels)
        : AudioDecoder(bits, rate, channels), m_BytesPerFrame(channels * bits / 8), m_Fade(channels)
    {
    }

    int decode(const uint8_t* p, int len, int32_t* out, int outLen) override
    {
        if (p == nullptr || out == nullptr || len <= 0 || len % m_BytesPerFrame != 0) {
            return -1;
        }
        const int frames = len / m_BytesPerFrame;
        const int samples = frames * channels();
        if (outLen < samples) {
            return -1;
        }
        if (bits() == 16) {
            for (int k = 0; k < samples; k++) {
                out[k] = int32_t(uint32_t(p[2 * k]) << 16 | uint32_t(p[2 * k + 1]) << 24);
            }
        } else {
            for (int k = 0; k < samples; k++) {
                out[k] = int32_t(uint32_t(p[3 * k]) << 8 | uint32_t(p[3 * k + 1]) << 16 | uint32_t(p[3 * k + 2]) << 24);
            }
        }
        m_Fade.decoded(out, frames);
        return frames;
    }

    int conceal(int frames, int32_t* out, int outLen) override { return m_Fade.conceal(frames, out, outLen); }

private:
    int m_BytesPerFrame;
    Fade m_Fade;
};

class FlacDecoder : public AudioDecoder
{
public:
    FlacDecoder(int bits, int rate, int channels) : AudioDecoder(bits, rate, channels), m_Fade(channels) {}

    int decode(const uint8_t* p, int len, int32_t* out, int outLen) override
    {
        const int frames = m_Flac.decode(p, len, out, outLen);
        if (frames < 0 || m_Flac.rate() != rate() || m_Flac.channels() != channels() || m_Flac.bits() != bits()) {
            return -1;
        }
        const int samples = frames * channels();
        for (int k = 0; k < samples; k++) {
            out[k] = scaled(out[k], bits());
        }
        m_Fade.decoded(out, frames);
        return frames;
    }

    int conceal(int frames, int32_t* out, int outLen) override { return m_Fade.conceal(frames, out, outLen); }

private:
    FlacFrames m_Flac;
    Fade m_Fade;
};

class OpusDecoder : public AudioDecoder
{
public:
    static constexpr int kRate = 48000;

    explicit OpusDecoder(int channels) : AudioDecoder(16, kRate, channels), m_Pcm(size_t(kMaxFrames * channels))
    {
        // Every layout through the multistream API: FL FR coupled in stream 0
        // and, for 2.1, the LFE alone in stream 1. The host's plain stereo
        // packets are valid 1-stream, 1-coupled multistream packets.
        const unsigned char mapping[] = {0, 1, 2};
        int error = 0;
        m_Decoder = opus_multistream_decoder_create(kRate, channels, channels - 1, 1, mapping, &error);
        if (error != OPUS_OK) {
            m_Decoder = nullptr;
        }
    }

    ~OpusDecoder() override
    {
        if (m_Decoder) {
            opus_multistream_decoder_destroy(m_Decoder);
        }
    }

    bool ok() const { return m_Decoder != nullptr; }

    int decode(const uint8_t* p, int len, int32_t* out, int outLen) override
    {
        if (!m_Decoder || p == nullptr || out == nullptr || len <= 0) {
            return -1;
        }
        const int maxFrames = std::min(outLen / channels(), kMaxFrames);
        const int frames = opus_multistream_decode(m_Decoder, p, len, m_Pcm.data(), maxFrames, 0);
        return frames <= 0 ? -1 : widen(frames, out);
    }

    // libopus's own concealment, carrying on from the decoder's state (the
    // host sends no FEC). `frames` must be a multiple of 2.5 ms (120 frames).
    int conceal(int frames, int32_t* out, int outLen) override
    {
        if (!m_Decoder || frames < 0 || out == nullptr || int64_t(outLen) < int64_t(frames) * channels()) {
            return -1;
        }
        if (frames == 0) {
            return 0;
        }
        const int got = opus_multistream_decode(m_Decoder, nullptr, 0, m_Pcm.data(), std::min(frames, kMaxFrames), 0);
        return got <= 0 ? -1 : widen(got, out);
    }

private:
    int widen(int frames, int32_t* out) const
    {
        const int samples = frames * channels();
        for (int k = 0; k < samples; k++) {
            out[k] = int32_t(m_Pcm[size_t(k)]) * 65536;
        }
        return frames;
    }

    OpusMSDecoder* m_Decoder = nullptr;
    std::vector<opus_int16> m_Pcm;
};

} // namespace

std::unique_ptr<AudioDecoder> AudioDecoder::create(int format, int rate, int channels)
{
    if (channels < 2 || channels > 3 || rate <= 0) {
        return nullptr;
    }
    switch (format) {
    case kPcm16:
        return std::make_unique<PcmDecoder>(16, rate, channels);
    case kPcm24:
        return std::make_unique<PcmDecoder>(24, rate, channels);
    case kFlac16:
        return std::make_unique<FlacDecoder>(16, rate, channels);
    case kFlac24:
        return std::make_unique<FlacDecoder>(24, rate, channels);
    case kOpus: {
        if (rate != OpusDecoder::kRate) {
            return nullptr;
        }
        auto d = std::make_unique<OpusDecoder>(channels);
        return d->ok() ? std::move(d) : nullptr;
    }
    default:
        return nullptr;
    }
}

} // namespace StrmQt
