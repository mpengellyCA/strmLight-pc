// AudioDecoder, ported from Android AudioDecoderTest (58811a9d), plus what
// Android could not test in the JVM: Opus through libopus, stereo and 2.1,
// and its packet loss concealment.
#include "audiodecoder.h"
#include "flacvectors.h"

#include <QTest>

#include <opus.h>
#include <opus_multistream.h>

#include <cmath>
#include <cstdlib>

using namespace StrmQt;

namespace {

int decode(AudioDecoder& d, const QByteArray& payload, std::vector<int32_t>& out, int len = -1)
{
    return d.decode(reinterpret_cast<const uint8_t*>(payload.constData()), len < 0 ? int(payload.size()) : len,
                    out.data(), int(out.size()));
}

int conceal(AudioDecoder& d, int frames, std::vector<int32_t>& out)
{
    return d.conceal(frames, out.data(), int(out.size()));
}

// A 10 ms Opus packet of a 440 Hz tone at 48 kHz, as the host encodes one:
// stereo with the plain encoder, 2.1 with a multistream of 2 streams, 1 coupled.
std::vector<QByteArray> opusPackets(int channels, int count)
{
    int error = 0;
    OpusEncoder* plain = nullptr;
    OpusMSEncoder* multi = nullptr;
    const unsigned char mapping[] = {0, 1, 2};
    if (channels == 2) {
        plain = opus_encoder_create(48000, 2, OPUS_APPLICATION_AUDIO, &error);
    } else {
        multi = opus_multistream_encoder_create(48000, channels, 2, 1, mapping, OPUS_APPLICATION_AUDIO, &error);
    }
    std::vector<QByteArray> packets;
    std::vector<opus_int16> pcm(size_t(480 * channels));
    for (int p = 0; p < count; p++) {
        for (int i = 0; i < 480; i++) {
            const double v = 8000 * std::sin(2 * M_PI * 440 * (p * 480 + i) / 48000.0);
            for (int c = 0; c < channels; c++) {
                pcm[size_t(i * channels + c)] = opus_int16(v);
            }
        }
        unsigned char buf[4000];
        const int n = plain ? opus_encode(plain, pcm.data(), 480, buf, sizeof(buf))
                            : opus_multistream_encode(multi, pcm.data(), 480, buf, sizeof(buf));
        packets.emplace_back(reinterpret_cast<const char*>(buf), n);
    }
    if (plain) {
        opus_encoder_destroy(plain);
    }
    if (multi) {
        opus_multistream_encoder_destroy(multi);
    }
    return packets;
}

} // namespace

class AudioDecoderTest : public QObject
{
    Q_OBJECT

private slots:
    void pcmDecodes16And24()
    {
        auto p16 = AudioDecoder::create(AudioDecoder::kPcm16, 48000, 2);
        QVERIFY(p16);
        QCOMPARE(p16->bits(), 16);
        QCOMPARE(p16->rate(), 48000);
        QCOMPARE(p16->channels(), 2);
        const QByteArray two = QByteArray::fromHex("0100ffffff7f0080");
        std::vector<int32_t> out(8, 0);
        QCOMPARE(decode(*p16, two, out), 2);
        QCOMPARE(out, (std::vector<int32_t>{1 << 16, -65536, 32767 << 16, INT32_MIN, 0, 0, 0, 0}));

        auto p24 = AudioDecoder::create(AudioDecoder::kPcm24, 96000, 3);
        QVERIFY(p24);
        QCOMPARE(p24->bits(), 24);
        QCOMPARE(p24->rate(), 96000);
        QCOMPARE(p24->channels(), 3);
        std::vector<int32_t> three(3);
        QCOMPARE(decode(*p24, QByteArray::fromHex("563412ffffff000080"), three), 1);
        QCOMPARE(three, (std::vector<int32_t>{0x123456 << 8, -256, INT32_MIN}));

        QCOMPARE(decode(*p16, two, out, 4), 1); // only len counts
        QCOMPARE(decode(*p16, two, out, 3), -1);
        QCOMPARE(decode(*p16, two, out, 0), -1);
        std::vector<int32_t> small(3);
        QCOMPARE(decode(*p16, two, small), -1);
        QCOMPARE(decode(*p24, QByteArray::fromHex("563412ffffff0000"), three), -1);
    }

    void concealFadesToSilence()
    {
        auto fresh = AudioDecoder::create(AudioDecoder::kPcm16, 48000, 2);
        std::vector<int32_t> out(480 * 2, 12345);
        QCOMPARE(conceal(*fresh, 480, out), 480);
        QVERIFY(std::all_of(out.begin(), out.end(), [](int32_t v) { return v == 0; }));

        auto d = AudioDecoder::create(AudioDecoder::kPcm24, 48000, 3);
        std::vector<int32_t> one(3);
        QCOMPARE(decode(*d, QByteArray::fromHex("000040" "0000c0" "010000"), one), 1);
        const std::vector<int32_t> last = one;
        std::vector<int32_t> faded(480 * 3);
        QCOMPARE(conceal(*d, 480, faded), 480);
        for (int c = 0; c < 3; c++) {
            const int64_t l = last[size_t(c)];
            QVERIFY(std::llabs(faded[size_t(c)] - l) <= std::llabs(l) / 480 + 1);
            int64_t previous = std::llabs(l);
            for (int i = 0; i < 480; i++) {
                const int64_t v = faded[size_t(i * 3 + c)];
                QVERIFY(v == 0 || (v > 0) == (l > 0));
                QVERIFY(std::llabs(v) <= previous);
                previous = std::llabs(v);
            }
            QCOMPARE(faded[size_t(479 * 3 + c)], 0);
        }
        std::vector<int32_t> again(480 * 3, 7);
        QCOMPARE(conceal(*d, 480, again), 480);
        QVERIFY(std::all_of(again.begin(), again.end(), [](int32_t v) { return v == 0; }));
        std::vector<int32_t> tooSmall(480 * 3 - 1);
        QCOMPARE(conceal(*d, 480, tooSmall), -1);
    }

    void flacDecodesThroughTheInterface()
    {
        struct Shape
        {
            int format, rate, channels, bits;
            const char* vector;
        };
        const Shape shapes[] = {
            {AudioDecoder::kFlac16, 44100, 2, 16, "flac-16-44100-2.json"},
            {AudioDecoder::kFlac16, 48000, 2, 16, "flac-16-48000-2.json"},
            {AudioDecoder::kFlac24, 48000, 3, 24, "flac-24-48000-3.json"},
            {AudioDecoder::kFlac24, 96000, 2, 24, "flac-24-96000-2.json"},
        };
        std::vector<int32_t> out(960 * 3);
        for (const Shape& s : shapes) {
            auto d = AudioDecoder::create(s.format, s.rate, s.channels);
            QVERIFY(d);
            QCOMPARE(d->bits(), s.bits);
            QCOMPARE(d->rate(), s.rate);
            QCOMPARE(d->channels(), s.channels);
            for (const Block& b : blocks(s.vector)) {
                QCOMPARE(decode(*d, b.frame, out), b.frames());
                for (size_t k = 0; k < b.pcm.size(); k++) {
                    QCOMPARE(out[k], int32_t(uint32_t(b.pcm[k]) << (32 - s.bits)));
                }
            }
        }
        const Block b48 = blocks("flac-16-48000-2.json")[3];
        QCOMPARE(decode(*AudioDecoder::create(AudioDecoder::kFlac16, 44100, 2), b48.frame, out), -1);
        QCOMPARE(decode(*AudioDecoder::create(AudioDecoder::kFlac16, 48000, 3), b48.frame, out), -1);
        QCOMPARE(decode(*AudioDecoder::create(AudioDecoder::kFlac24, 48000, 2), b48.frame, out), -1);
        QCOMPARE(decode(*AudioDecoder::create(AudioDecoder::kFlac16, 48000, 3),
                        blocks("flac-24-48000-3.json")[3].frame, out),
                 -1);

        auto d = AudioDecoder::create(AudioDecoder::kFlac16, 48000, 2);
        QByteArray corrupt = b48.frame;
        corrupt[corrupt.size() / 2] = char(corrupt[corrupt.size() / 2] ^ 0x10);
        QCOMPARE(decode(*d, corrupt, out), -1);
        QCOMPARE(decode(*d, b48.frame, out, int(b48.frame.size()) - 1), -1);
        std::vector<int32_t> small(b48.pcm.size() - 1);
        QCOMPARE(decode(*d, b48.frame, small), -1);

        // The fade starts from the last good decode; a corrupt one in between does not move it.
        QCOMPARE(decode(*d, b48.frame, out), b48.frames());
        const int64_t lastL = out[size_t(479 * 2)], lastR = out[size_t(479 * 2 + 1)];
        QVERIFY(lastL != 0 && lastR != 0);
        QCOMPARE(decode(*d, corrupt, out), -1);
        std::vector<int32_t> faded(480 * 2);
        QCOMPARE(conceal(*d, 480, faded), 480);
        QVERIFY(std::llabs(faded[0] - lastL) <= std::llabs(lastL) / 480 + 1);
        QVERIFY(std::llabs(faded[1] - lastR) <= std::llabs(lastR) / 480 + 1);
        QCOMPARE(faded[479 * 2], 0);
        QCOMPARE(faded[479 * 2 + 1], 0);
        QCOMPARE(conceal(*d, 480, faded), 480);
        QVERIFY(std::all_of(faded.begin(), faded.end(), [](int32_t v) { return v == 0; }));
        std::vector<int32_t> tooSmall(959);
        QCOMPARE(conceal(*d, 480, tooSmall), -1);
    }

    void anUnknownFormatIsRefused()
    {
        QVERIFY(!AudioDecoder::create(9, 48000, 2));
        QVERIFY(!AudioDecoder::create(AudioDecoder::kPcm16, 0, 2));
        QVERIFY(!AudioDecoder::create(AudioDecoder::kOpus, 44100, 2)); // Opus is 48 kHz only
    }

    void aChannelCountOtherThan2Or3IsRefused()
    {
        QVERIFY(!AudioDecoder::create(AudioDecoder::kPcm16, 48000, 6));
        QVERIFY(!AudioDecoder::create(AudioDecoder::kPcm16, 48000, 1));
    }

    // PC only: the host's Opus, stereo (a plain stream) and 2.1 (2 streams, 1 coupled).
    void opusDecodesTheHostsPackets()
    {
        for (int channels : {2, 3}) {
            auto d = AudioDecoder::create(AudioDecoder::kOpus, 48000, channels);
            QVERIFY(d);
            QCOMPARE(d->bits(), 16);
            QCOMPARE(d->channels(), channels);
            std::vector<int32_t> out(size_t(AudioDecoder::kMaxFrames * channels));
            double energy = 0;
            const auto packets = opusPackets(channels, 20);
            for (const QByteArray& p : packets) {
                QCOMPARE(decode(*d, p, out), 480);
                for (int i = 0; i < 480 * channels; i++) {
                    QCOMPARE(out[size_t(i)] % 65536, 0); // int16 scaled to full scale
                    energy += std::abs(double(out[size_t(i)]));
                }
            }
            QVERIFY(energy > 0);
            QCOMPARE(decode(*d, packets[0], out, 0), -1);
            QCOMPARE(decode(*d, QByteArray(), out), -1);
        }
    }

    // PC only: a lost Opus block is libopus's concealment (carrying the tone on), not a fade.
    void opusConcealsWithItsOwnPlc()
    {
        auto d = AudioDecoder::create(AudioDecoder::kOpus, 48000, 2);
        std::vector<int32_t> out(size_t(AudioDecoder::kMaxFrames * 2));
        for (const QByteArray& p : opusPackets(2, 20)) {
            QCOMPARE(decode(*d, p, out), 480);
        }
        std::vector<int32_t> lost(480 * 2, 0);
        QCOMPARE(conceal(*d, 480, lost), 480);
        double energy = 0;
        for (int32_t v : lost) {
            energy += std::abs(double(v));
        }
        QVERIFY2(energy > 0, "PLC carries the sound on");
        QCOMPARE(conceal(*d, 0, lost), 0);
        std::vector<int32_t> tooSmall(959);
        QCOMPARE(conceal(*d, 480, tooSmall), -1);
    }
};

int runAudioDecoderTests(int argc, char** argv)
{
    AudioDecoderTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_audiodecoder.moc"
