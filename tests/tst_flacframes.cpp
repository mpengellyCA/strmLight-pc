// FlacFrames, ported from Android FlacFramesTest (58811a9d), against the
// shared vectors audio/flac-*.json (the host's libFLAC frames) and
// audio/flac-extra.json (flac 1.5.0's, for what the host never writes).
#include "flacframes.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTest>

#include <atomic>
#include <cstdlib>
#include <functional>
#include <new>
#include <random>

using namespace StrmQt;

// Counts what this thread allocates while asked to, for decodesWithoutAllocating.
namespace {
thread_local bool t_Counting = false;
std::atomic<long> g_Allocations{0};
} // namespace

void* operator new(std::size_t size)
{
    if (t_Counting) {
        g_Allocations++;
    }
    if (void* p = std::malloc(size ? size : 1)) {
        return p;
    }
    throw std::bad_alloc();
}

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"
void operator delete(void* p) noexcept
{
    std::free(p);
}

void operator delete(void* p, std::size_t) noexcept
{
    std::free(p);
}
#pragma GCC diagnostic pop

namespace {

struct Block
{
    QString where;
    int bits = 0, channels = 0, rate = 0;
    QByteArray frame;
    std::vector<int32_t> pcm; // interleaved, at the frame's own depth
    int frames() const { return int(pcm.size()) / channels; }
};

const char* kHostVectors[] = {"flac-16-44100-2.json", "flac-16-48000-2.json", "flac-24-48000-3.json",
                              "flac-24-96000-2.json"};

std::vector<int32_t> samples(const QByteArray& pcm, int bits)
{
    const int width = (bits + 7) / 8;
    std::vector<int32_t> s(size_t(pcm.size() / width));
    for (size_t i = 0; i < s.size(); i++) {
        uint32_t v = 0;
        for (int b = width - 1; b >= 0; b--) {
            v = (v << 8) | uint8_t(pcm[int(i) * width + b]);
        }
        const int shift = 32 - 8 * width;
        s[i] = int32_t(v << shift) >> shift;
    }
    return s;
}

// The blocks of a vector file. Bits, channels and rate come from each block
// when it has them (flac-extra.json), else from the top of the file.
std::vector<Block> blocks(const QString& name)
{
    QFile file(":/vectors/audio/" + name);
    if (!file.open(QIODevice::ReadOnly)) {
        qFatal("no vector %s", qPrintable(name));
    }
    const QJsonObject top = QJsonDocument::fromJson(file.readAll()).object();
    std::vector<Block> out;
    for (const QJsonValue& v : top.value("blocks").toArray()) {
        const QJsonObject o = v.toObject();
        const QJsonObject& from = o.contains("bits") ? o : top;
        Block b;
        b.where = QString("%1 block %2").arg(name).arg(out.size());
        b.bits = from.value("bits").toInt();
        b.channels = from.value("channels").toInt();
        b.rate = from.value("rate").toInt();
        b.frame = QByteArray::fromHex(o.value("frameHex").toString().toLatin1());
        b.pcm = samples(QByteArray::fromHex(o.value("pcmHex").toString().toLatin1()), b.bits);
        if (b.pcm.size() % size_t(b.channels) != 0) {
            qFatal("%s: pcm is not whole frames", qPrintable(b.where));
        }
        out.push_back(b);
    }
    if (out.empty()) {
        qFatal("%s has no blocks", qPrintable(name));
    }
    return out;
}

int decode(FlacFrames& flac, const QByteArray& f, std::vector<int32_t>& out, int len = -1)
{
    return flac.decode(reinterpret_cast<const uint8_t*>(f.constData()), len < 0 ? int(f.size()) : len, out.data(),
                       int(out.size()));
}

bool decodesBitExact(const std::vector<Block>& list)
{
    FlacFrames flac;
    std::vector<int32_t> out(65535 * 8);
    for (const Block& b : list) {
        const int n = decode(flac, b.frame, out);
        if (n != b.frames() || flac.bits() != b.bits || flac.channels() != b.channels || flac.rate() != b.rate
            || !std::equal(b.pcm.begin(), b.pcm.end(), out.begin())) {
            qWarning("%s: decoded %d, bits %d, channels %d, rate %d", qPrintable(b.where), n, flac.bits(),
                     flac.channels(), flac.rate());
            return false;
        }
    }
    return true;
}

// ---- Hand-made frames, for what no encoder writes ----

// Writes bits most significant first, as FLAC does.
class Bits
{
public:
    Bits& put(int64_t value, int bits)
    {
        for (int i = bits - 1; i >= 0; i--) {
            m_Acc = (m_Acc << 1) | int((uint64_t(value) >> i) & 1);
            if (++m_N == 8) {
                m_Bytes.append(char(m_Acc));
                m_Acc = 0;
                m_N = 0;
            }
        }
        return *this;
    }
    Bits& unary(int zeros)
    {
        for (int i = 0; i < zeros; i++) {
            put(0, 1);
        }
        return put(1, 1);
    }
    Bits& rice(int value, int k)
    {
        const int64_t u = value >= 0 ? 2LL * value : -2LL * value - 1;
        unary(int(u >> k));
        return put(u, k);
    }
    Bits& align()
    {
        while (m_N != 0) {
            put(0, 1);
        }
        return *this;
    }
    QByteArray bytes() const { return m_Bytes; }

private:
    QByteArray m_Bytes;
    int m_Acc = 0;
    int m_N = 0;
};

int crc8(const QByteArray& b, int len)
{
    int c = 0;
    for (int i = 0; i < len; i++) {
        c ^= uint8_t(b[i]);
        for (int k = 0; k < 8; k++) {
            c = (c & 0x80) ? ((c << 1) ^ 0x07) & 0xff : (c << 1) & 0xff;
        }
    }
    return c;
}

int crc16(const QByteArray& b, int len)
{
    int c = 0;
    for (int i = 0; i < len; i++) {
        c ^= uint8_t(b[i]) << 8;
        for (int k = 0; k < 8; k++) {
            c = (c & 0x8000) ? ((c << 1) ^ 0x8005) & 0xffff : (c << 1) & 0xffff;
        }
    }
    return c;
}

struct Header
{
    int variable = 0;
    int blockCode = 7;
    int rateCode = 10;
    int channelCode = 1;
    int bitsCode = 4;
    int reserved = 0;
    std::vector<int> number{0}; // the coded number's bytes; frame 0
    int blockSize = 16;
    int rateField = 0;
};

Header mono()
{
    Header h;
    h.channelCode = 0;
    return h;
}

QByteArray frame(const Header& h, Bits body)
{
    Bits w;
    w.put(0x3ffe, 14).put(0, 1).put(h.variable, 1);
    w.put(h.blockCode, 4).put(h.rateCode, 4).put(h.channelCode, 4).put(h.bitsCode, 3).put(h.reserved, 1);
    for (int b : h.number) {
        w.put(b, 8);
    }
    if (h.blockCode == 6) {
        w.put(h.blockSize - 1, 8);
    } else if (h.blockCode == 7) {
        w.put(h.blockSize - 1, 16);
    }
    if (h.rateCode == 12) {
        w.put(h.rateField, 8);
    } else if (h.rateCode == 13 || h.rateCode == 14) {
        w.put(h.rateField, 16);
    }
    QByteArray f = w.bytes();
    f.append(char(crc8(f, int(f.size()))));
    f.append(body.align().bytes());
    f.append(2, 0);
    const int crc = crc16(f, int(f.size()) - 2);
    f[f.size() - 2] = char(crc >> 8);
    f[f.size() - 1] = char(crc);
    return f;
}

Bits& verbatim(Bits& w, int bits, std::initializer_list<int> samples)
{
    w.put(0, 1).put(1, 6).put(0, 1);
    for (int s : samples) {
        w.put(s, bits);
    }
    return w;
}

Bits constant16()
{
    return Bits().put(0, 1).put(0, 6).put(0, 1).put(3, 16);
}

// An LPC order-1 subframe of 16 16-bit samples with the given precision code and shift.
Bits lpc(int precisionCode, int shift)
{
    Bits w;
    w.put(0, 1).put(32, 6).put(0, 1).put(100, 16);
    w.put(precisionCode, 4).put(shift, 5).put(1, precisionCode + 1);
    w.put(0, 2).put(0, 4).put(0, 4);
    for (int i = 1; i < 16; i++) {
        w.rice(0, 0);
    }
    return w;
}

// The header's length through its CRC-8, for a frame written by libFLAC.
int headerLength(const QByteArray& f)
{
    int p = 4;
    const int first = uint8_t(f[p]);
    int ones = 0;
    while (ones < 8 && (first & (0x80 >> ones))) {
        ones++;
    }
    p += std::max(ones, 1);
    const int bs = uint8_t(f[2]) >> 4;
    const int sr = uint8_t(f[2]) & 0x0f;
    p += bs == 6 ? 1 : bs == 7 ? 2 : 0;
    p += sr == 12 ? 1 : (sr == 13 || sr == 14) ? 2 : 0;
    return p + 1;
}

} // namespace

class FlacFramesTest : public QObject
{
    Q_OBJECT

private slots:
    void matchesTheHostVectors()
    {
        for (const char* name : kHostVectors) {
            const auto list = blocks(name);
            QCOMPARE(int(list.size()), 20);
            QVERIFY2(decodesBitExact(list), name);
        }
    }

    // LPC to order 32 (also at 24 bits), wasted bits at 16 bits, 8-bit, odd and short blocks, 6 channels.
    void matchesTheFlacToolsVectors()
    {
        QVERIFY(decodesBitExact(blocks("flac-extra.json")));
    }

    void aCorruptFrameIsRejected()
    {
        FlacFrames flac;
        std::vector<int32_t> out(65535 * 8);
        for (const char* name : {"flac-16-48000-2.json", "flac-extra.json"}) {
            for (const Block& b : blocks(name)) {
                if (b.frame.size() > 600) {
                    continue; // every bit of the short frames is plenty
                }
                // Any one bit flipped fails the header's CRC-8 or the frame's CRC-16 (or the sync code).
                for (int bit = 0; bit < b.frame.size() * 8; bit++) {
                    QByteArray bad = b.frame;
                    bad[bit / 8] = char(bad[bit / 8] ^ (0x80 >> (bit % 8)));
                    QVERIFY2(decode(flac, bad, out) == -1, qPrintable(b.where + " bit " + QString::number(bit)));
                }
                QCOMPARE(decode(flac, b.frame, out, int(b.frame.size()) - 1), -1);
                QCOMPARE(decode(flac, b.frame + QByteArray(1, 0), out), -1);
                QCOMPARE(decode(flac, b.frame, out), b.frames());
            }
        }
        const Block b = blocks("flac-16-48000-2.json")[0];
        // Nothing at all, or an output too small for the block.
        QCOMPARE(decode(flac, b.frame, out, 0), -1);
        QCOMPARE(flac.decode(nullptr, 0, out.data(), int(out.size())), -1);
        std::vector<int32_t> small(b.pcm.size() - 1);
        QCOMPARE(decode(flac, b.frame, small), -1);
        QCOMPARE(flac.decode(reinterpret_cast<const uint8_t*>(b.frame.constData()), int(b.frame.size()), nullptr, 0),
                 -1);
    }

    void decodesWithoutAllocating()
    {
        std::vector<Block> list;
        for (const char* name : kHostVectors) {
            for (const Block& b : blocks(name)) {
                list.push_back(b);
            }
        }
        for (const Block& b : blocks("flac-extra.json")) {
            list.push_back(b);
        }
        FlacFrames flac;
        std::vector<int32_t> out(65535 * 8);
        for (const Block& b : list) {
            decode(flac, b.frame, out); // warm-up: the scratch grows to the largest block
        }
        long frames = 0;
        g_Allocations = 0;
        t_Counting = true;
        for (int round = 0; round < 20; round++) {
            for (const Block& b : list) {
                frames += flac.decode(reinterpret_cast<const uint8_t*>(b.frame.constData()), int(b.frame.size()),
                                      out.data(), int(out.size()));
            }
        }
        t_Counting = false;
        QVERIFY(frames > 0);
        QCOMPARE(g_Allocations.load(), 0L);
    }

    void escapedPartitionsAreRead()
    {
        // Mono, 16 bits, 16 samples; fixed order 2, Rice (4-bit) with partition order 1: an escaped
        // partition of 7-bit samples, then a Rice-coded one.
        int want[16];
        Bits w;
        w.put(0, 1).put(8 + 2, 6).put(0, 1);
        want[0] = 1000;
        want[1] = 1010;
        w.put(want[0], 16).put(want[1], 16);
        w.put(0, 2).put(1, 4);
        const int res[] = {5, -64, 63, 0, -1, 17, -30, 2, 9, -9, 100, -100, 3, 0};
        w.put(15, 4).put(7, 5);
        for (int i = 0; i < 6; i++) {
            w.put(res[i], 7);
        }
        w.put(4, 4);
        for (int i = 6; i < 14; i++) {
            w.rice(res[i], 4);
        }
        for (int i = 2; i < 16; i++) {
            want[i] = 2 * want[i - 1] - want[i - 2] + res[i - 2];
        }
        FlacFrames flac;
        std::vector<int32_t> out(64 * 8);
        QCOMPARE(decode(flac, frame(mono(), w), out), 16);
        QVERIFY(std::equal(want, want + 16, out.begin()));

        // Rice2 (5-bit parameters): its escape is 31, and an escape of width 0 is all zeros.
        Bits w2;
        w2.put(0, 1).put(8, 6).put(0, 1); // fixed order 0: the residual is the signal
        w2.put(1, 2).put(2, 4);
        w2.put(31, 5).put(0, 5); // 4 zeros
        w2.put(31, 5).put(16, 5).put(-32768, 16).put(32767, 16).put(1, 16).put(-1, 16);
        w2.put(20, 5);
        for (int r : {-500000, 600000, 0, 7}) {
            w2.rice(r, 20);
        }
        w2.put(0, 5);
        for (int r : {0, -1, 1, 0}) {
            w2.rice(r, 0);
        }
        Header h2 = mono();
        h2.bitsCode = 6; // 24 bits
        QCOMPARE(decode(flac, frame(h2, w2), out), 16);
        const int32_t want2[] = {0, 0, 0, 0, -32768, 32767, 1, -1, -500000, 600000, 0, 7, 0, -1, 1, 0};
        QVERIFY(std::equal(want2, want2 + 16, out.begin()));
    }

    void aSevenByteSampleNumberIsRead()
    {
        // Variable block sizes: the number is the first sample's, up to 36 bits in 7 bytes.
        const int64_t sample = 0xFFFFFFFFFLL - 5;
        Header h = mono();
        h.variable = 1;
        h.number = {0xFE,
                    0x80 | int((sample >> 30) & 0x3f),
                    0x80 | int((sample >> 24) & 0x3f),
                    0x80 | int((sample >> 18) & 0x3f),
                    0x80 | int((sample >> 12) & 0x3f),
                    0x80 | int((sample >> 6) & 0x3f),
                    0x80 | int(sample & 0x3f)};
        h.blockCode = 6;
        h.blockSize = 3;
        Bits body;
        FlacFrames flac;
        std::vector<int32_t> out(3);
        QCOMPARE(decode(flac, frame(h, verbatim(body, 16, {1, -2, 3})), out), 3);
        QCOMPARE(out, (std::vector<int32_t>{1, -2, 3}));
        QVERIFY(flac.variableBlocks());
        QCOMPARE(flac.number(), sample);

        // A two-byte frame number with fixed block sizes.
        Header h2 = mono();
        h2.number = {0xC0 | (300 >> 6), 0x80 | (300 & 0x3f)};
        h2.blockCode = 6;
        h2.blockSize = 1;
        Bits body2;
        QCOMPARE(decode(flac, frame(h2, verbatim(body2, 16, {9})), out), 1);
        QCOMPARE(flac.number(), int64_t(300));
        QVERIFY(!flac.variableBlocks());

        // A continuation byte that is not 10xxxxxx, a lone continuation byte, or 0xFF: no number.
        for (const std::vector<int>& bad : std::vector<std::vector<int>>{
                 {0xC1, 0x01}, {0x80}, {0xFF, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80}}) {
            Header hb = mono();
            hb.number = bad;
            hb.blockCode = 6;
            hb.blockSize = 1;
            Bits b;
            QCOMPARE(decode(flac, frame(hb, verbatim(b, 16, {9})), out), -1);
        }
    }

    void theHeaderCodesAreRead()
    {
        // Block-size codes: 1 is 192, 2-5 are 576 * 2^(n-2), 8-15 are 256 * 2^(n-8) (to 32768).
        const int sizes[] = {0, 192, 576, 1152, 2304, 4608, 0, 0, 256, 512, 1024, 2048, 4096, 8192, 16384, 32768};
        FlacFrames flac;
        std::vector<int32_t> out(32768);
        for (int code = 1; code < 16; code++) {
            if (code == 6 || code == 7) {
                continue;
            }
            Header h = mono();
            h.blockCode = code;
            QCOMPARE(decode(flac, frame(h, Bits().put(0, 1).put(0, 6).put(0, 1).put(-7, 16)), out), sizes[code]);
            QCOMPARE(out[size_t(sizes[code] - 1)], -7);
        }
        // The largest block size, in the 16-bit field.
        Header big = mono();
        big.blockSize = 65535;
        std::vector<int32_t> wide(65535);
        QCOMPARE(decode(flac, frame(big, Bits().put(0, 1).put(0, 6).put(0, 1).put(5, 16)), wide), 65535);
        QCOMPARE(wide[65534], 5);
        // Sample-rate codes 1-11, then kHz (12), Hz (13) and tens of Hz (14) at the end of the header.
        const int rates[] = {0, 88200, 176400, 192000, 8000, 16000, 22050, 24000, 32000, 44100, 48000, 96000};
        for (int code = 1; code <= 14; code++) {
            Header h = mono();
            h.rateCode = code;
            h.rateField = code == 12 ? 200 : code == 13 ? 37800 : 9601;
            QCOMPARE(decode(flac, frame(h, Bits().put(0, 1).put(0, 6).put(0, 1).put(0, 16)), out), 16);
            const int want = code <= 11 ? rates[code] : code == 12 ? 200000 : code == 13 ? 37800 : 96010;
            QCOMPARE(flac.rate(), want);
        }
        // Bit depths 8, 12, 16, 20 and 24; channel counts 1 to 8.
        const int depths[] = {0, 8, 12, 0, 16, 20, 24};
        for (int code : {1, 2, 4, 5, 6}) {
            Header h = mono();
            h.bitsCode = code;
            h.blockCode = 6;
            h.blockSize = 2;
            const int min = -(1 << (depths[code] - 1));
            const int max = (1 << (depths[code] - 1)) - 1;
            Bits b;
            std::vector<int32_t> two(2);
            QCOMPARE(decode(flac, frame(h, verbatim(b, depths[code], {min, max})), two), 2);
            QCOMPARE(flac.bits(), depths[code]);
            QCOMPARE(two, (std::vector<int32_t>{min, max}));
        }
        for (int code = 0; code < 8; code++) {
            Header h;
            h.channelCode = code;
            h.blockCode = 6;
            h.blockSize = 2;
            Bits w;
            for (int c = 0; c <= code; c++) {
                verbatim(w, 16, {10 * c, -10 * c - 1});
            }
            QCOMPARE(decode(flac, frame(h, w), out), 2);
            QCOMPARE(flac.channels(), code + 1);
            for (int c = 0; c <= code; c++) {
                QCOMPARE(out[size_t(c)], 10 * c);
                QCOMPARE(out[size_t(code + 1 + c)], -10 * c - 1);
            }
        }
    }

    void whatNeedsStreamInfoOrIsReservedIsRejected()
    {
        FlacFrames flac;
        std::vector<int32_t> out(1024);
        // A valid baseline first, so that each change below is what makes it fail.
        QCOMPARE(decode(flac, frame(mono(), constant16()), out), 16);
        QCOMPARE(decode(flac, frame(mono(), lpc(3, 0)), out), 16);
        QCOMPARE(out[15], 100);

        const std::vector<std::function<void(Header&)>> edits{
            [](Header& h) { h.blockCode = 0; },    // reserved block-size code
            [](Header& h) { h.rateCode = 0; },     // rate from STREAMINFO
            [](Header& h) { h.rateCode = 15; },    // forbidden rate code
            [](Header& h) { h.bitsCode = 0; },     // depth from STREAMINFO
            [](Header& h) { h.bitsCode = 3; },     // reserved depth
            [](Header& h) { h.bitsCode = 7; },     // 32 bits: refused
            [](Header& h) { h.reserved = 1; },     // the reserved header bit
            [](Header& h) { h.channelCode = 11; }, // reserved channel codes
            [](Header& h) { h.channelCode = 15; },
            [](Header& h) {
                h.rateCode = 13; // a sample rate of 0 Hz
                h.rateField = 0;
            },
        };
        for (size_t i = 0; i < edits.size(); i++) {
            Header h = mono();
            edits[i](h);
            Bits body;
            const int channels = h.channelCode < 8 ? h.channelCode + 1 : 2;
            for (int c = 0; c < channels; c++) {
                body.put(0, 1).put(0, 6).put(0, 1).put(0, h.bitsCode == 7 ? 32 : 16);
            }
            QVERIFY2(decode(flac, frame(h, body), out) == -1, qPrintable(QString("case %1").arg(i)));
        }

        // Subframes: reserved types, a set padding bit, an LPC precision of 16, a negative LPC
        // shift, a reserved residual method, a predictor longer than the block, partitions of no
        // samples, bits left over before the CRC, as many wasted bits as there are bits, and a
        // residual too big for 32 bits.
        std::vector<Bits> bodies;
        bodies.push_back(Bits().put(0, 1).put(2, 6).put(0, 1));
        bodies.push_back(Bits().put(0, 1).put(13, 6).put(0, 1));
        bodies.push_back(Bits().put(1, 1).put(0, 6).put(0, 1).put(0, 16));
        bodies.push_back(lpc(15, 0));
        bodies.push_back(lpc(3, -1));
        bodies.push_back(Bits().put(0, 1).put(8, 6).put(0, 1).put(2, 2).put(0, 4).put(0, 4));
        bodies.push_back(Bits().put(0, 1).put(63, 6).put(0, 1)); // LPC order 32 on a 16-sample block
        bodies.push_back(Bits().put(0, 1).put(8, 6).put(0, 1).put(0, 2).put(5, 4)); // 32 partitions of 16
        bodies.push_back(constant16().put(0, 8));                                   // a stray byte
        bodies.push_back(Bits().put(0, 1).put(0, 6).put(1, 1).unary(15));           // 16 wasted bits of 16
        // A Rice2 residual whose quotient and 30-bit remainder fold to 33 bits.
        Bits huge;
        huge.put(0, 1).put(8, 6).put(0, 1).put(1, 2).put(0, 4).put(30, 5);
        huge.unary(4).put(0, 30);
        for (int i = 1; i < 16; i++) {
            huge.rice(0, 30);
        }
        bodies.push_back(huge);
        for (size_t i = 0; i < bodies.size(); i++) {
            QVERIFY2(decode(flac, frame(mono(), bodies[i]), out) == -1, qPrintable(QString("subframe %1").arg(i)));
        }

        // A 15-sample block cannot be split into 2 partitions, even though two of 7 are all there.
        Header odd = mono();
        odd.blockSize = 15;
        Bits halves;
        halves.put(0, 1).put(8, 6).put(0, 1).put(0, 2).put(1, 4);
        for (int part = 0; part < 2; part++) {
            halves.put(2, 4);
            for (int i = 0; i < 7; i++) {
                halves.rice(i - 3, 2);
            }
        }
        QCOMPARE(decode(flac, frame(odd, halves), out), -1);
    }

    void garbageWithValidChecksumsNeverThrows()
    {
        // Corruption the CRCs cannot see: change bytes after the header and fix the CRC-16 up, so
        // every subframe parser meets nonsense. -1 or a block, never a crash (run under
        // -fsanitize=undefined for the no-UB half of that).
        std::vector<Block> list = blocks("flac-24-48000-3.json");
        for (const Block& b : blocks("flac-extra.json")) {
            list.push_back(b);
        }
        FlacFrames flac;
        std::vector<int32_t> out(65535 * 8);
        std::mt19937 random(9639);
        auto below = [&](int n) { return int(random() % uint32_t(n)); };
        int rejected = 0;
        for (int round = 0; round < 3000; round++) {
            const Block& b = list[size_t(below(int(list.size())))];
            QByteArray f = b.frame;
            const int headerEnd = headerLength(f);
            const int edits = 1 + below(4);
            for (int e = 0; e < edits; e++) {
                const int at = headerEnd + below(int(f.size()) - 2 - headerEnd);
                f[at] = below(4) == 0 ? char(below(256)) : char(f[at] ^ (1 << below(8)));
            }
            const int len = below(8) == 0 ? headerEnd + 2 + below(int(f.size()) - headerEnd - 2) : int(f.size());
            const int crc = crc16(f, len - 2);
            f[len - 2] = char(crc >> 8);
            f[len - 1] = char(crc);
            const int n = decode(flac, f, out, len);
            QVERIFY(n == -1 || n == b.frames());
            if (n < 0) {
                rejected++;
            }
        }
        QVERIFY2(rejected > 0, "some garbage must be caught by the parse itself");
        QVERIFY(decodesBitExact(blocks("flac-24-96000-2.json")));
    }
};

int runFlacFramesTests(int argc, char** argv)
{
    FlacFramesTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_flacframes.moc"
