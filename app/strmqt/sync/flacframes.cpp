#include "flacframes.h"

// Java's int wraps where C++'s signed arithmetic is undefined, so every sum
// that garbage (with valid checksums) could overflow is done in uint32_t and
// cast back: the same bits Android gets, with no undefined behaviour.

namespace StrmQt {

namespace {

struct Tables
{
    uint8_t crc8[256];
    uint16_t crc16[256];
    Tables()
    {
        for (int i = 0; i < 256; i++) {
            unsigned c8 = unsigned(i);
            unsigned c16 = unsigned(i) << 8;
            for (int k = 0; k < 8; k++) {
                c8 = (c8 & 0x80) ? (c8 << 1) ^ 0x07 : c8 << 1;
                c16 = (c16 & 0x8000) ? (c16 << 1) ^ 0x8005 : c16 << 1;
            }
            crc8[i] = uint8_t(c8);
            crc16[i] = uint16_t(c16);
        }
    }
};

const Tables& tables()
{
    static const Tables t;
    return t;
}

// Sample rates of codes 1-11.
const int kRates[] = {0, 88200, 176400, 192000, 8000, 16000, 22050, 24000, 32000, 44100, 48000, 96000};
// Bit depths of codes 0-7. 0 marks STREAMINFO's (0), the reserved 3, and 32 bits (7), refused.
const int kDepths[] = {0, 8, 12, 0, 16, 20, 24, 0};

int crc8(const uint8_t* b, int len)
{
    const auto& t = tables();
    unsigned c = 0;
    for (int i = 0; i < len; i++) {
        c = t.crc8[c ^ b[i]];
    }
    return int(c);
}

int crc16(const uint8_t* b, int len)
{
    const auto& t = tables();
    unsigned c = 0;
    for (int i = 0; i < len; i++) {
        c = ((c << 8) & 0xffff) ^ t.crc16[(c >> 8) ^ b[i]];
    }
    return int(c);
}

inline int32_t wrap(uint32_t v)
{
    return int32_t(v);
}

inline uint32_t u(int32_t v)
{
    return uint32_t(v);
}

} // namespace

int FlacFrames::decode(const uint8_t* frame, int len, int32_t* out, int outLen)
{
    int n;
    try {
        n = decodeOrThrow(frame, len, out, outLen);
    } catch (const Bad&) {
        n = -1;
    }
    m_Buf = nullptr;
    if (n < 0) {
        m_Rate = m_Channels = m_Bits = 0;
    }
    return n;
}

int FlacFrames::decodeOrThrow(const uint8_t* frame, int len, int32_t* out, int outLen)
{
    m_Rate = m_Channels = m_Bits = 0;
    // Sync (14 bits), a reserved 0, the blocking strategy, four codes, a reserved 0, a coded
    // number, the optional block size and rate, CRC-8; the subframes; padding, CRC-16.
    if (frame == nullptr || out == nullptr || len < 8) {
        return -1;
    }
    if (frame[0] != 0xff || (frame[1] & 0xfe) != 0xf8) {
        return -1;
    }
    m_Variable = (frame[1] & 1) != 0;
    const int blockCode = frame[2] >> 4;
    const int rateCode = frame[2] & 0x0f;
    const int channelCode = frame[3] >> 4;
    const int depth = kDepths[(frame[3] & 0x0e) >> 1];
    if (blockCode == 0 || rateCode == 0 || rateCode == 15 || channelCode > 10 || depth == 0 || (frame[3] & 1)) {
        return -1;
    }
    // The coded number, UTF-8 style: 0xxxxxxx, or n leading ones and n-1 bytes of 10xxxxxx (n ≤ 7).
    int p = 4;
    const int first = frame[p++];
    int follow = 0;
    while (follow < 8 && (first & (0x80 >> follow))) {
        follow++;
    }
    if (follow == 1 || follow > 7) {
        return -1;
    }
    int64_t number = follow == 0 ? first : (first & (0x7f >> follow));
    for (int i = 1; i < follow; i++) {
        if (p >= len) {
            return -1;
        }
        const int b = frame[p++];
        if ((b & 0xc0) != 0x80) {
            return -1;
        }
        number = (number << 6) | (b & 0x3f);
    }
    int blockSize;
    if (blockCode == 1) {
        blockSize = 192;
    } else if (blockCode <= 5) {
        blockSize = 576 << (blockCode - 2);
    } else if (blockCode == 6) {
        if (p + 1 > len) {
            return -1;
        }
        blockSize = frame[p++] + 1;
    } else if (blockCode == 7) {
        if (p + 2 > len) {
            return -1;
        }
        blockSize = (frame[p] << 8 | frame[p + 1]) + 1;
        p += 2;
    } else {
        blockSize = 256 << (blockCode - 8);
    }
    if (blockSize > kMaxBlock) {
        return -1;
    }
    int hz;
    if (rateCode <= 11) {
        hz = kRates[rateCode];
    } else if (rateCode == 12) {
        if (p + 1 > len) {
            return -1;
        }
        hz = frame[p++] * 1000;
    } else {
        if (p + 2 > len) {
            return -1;
        }
        hz = frame[p] << 8 | frame[p + 1];
        p += 2;
        if (rateCode == 14) {
            hz *= 10;
        }
    }
    if (hz == 0) {
        return -1;
    }
    // The header's CRC-8 covers everything before it; the frame's CRC-16 everything before it.
    if (p + 1 + 2 > len || crc8(frame, p) != frame[p]) {
        return -1;
    }
    p++;
    if (crc16(frame, len - 2) != (frame[len - 2] << 8 | frame[len - 1])) {
        return -1;
    }
    const int nch = channelCode < 8 ? channelCode + 1 : 2;
    if (outLen < blockSize * nch) {
        return -1;
    }
    for (int c = 0; c < nch; c++) {
        if (int(m_Chan[c].size()) < blockSize) {
            m_Chan[c].resize(size_t(blockSize)); // grows to the largest block, then stays
        }
    }
    m_Buf = frame;
    m_Pos = int64_t(p) * 8;
    m_End = int64_t(len - 2) * 8;
    for (int c = 0; c < nch; c++) {
        // The side channel of a stereo pair carries one bit more.
        const bool side = (channelCode == 8 || channelCode == 10) ? c == 1 : (channelCode == 9 && c == 0);
        subframe(m_Chan[c].data(), blockSize, depth + (side ? 1 : 0));
    }
    // Zero padding to a byte, then the CRC-16: nothing may be left over.
    m_Pos = (m_Pos + 7) & ~int64_t(7);
    if (m_Pos != m_End) {
        throw Bad{};
    }
    decorrelate(channelCode, blockSize);
    for (int c = 0; c < nch; c++) {
        const int32_t* s = m_Chan[c].data();
        for (int i = 0, k = c; i < blockSize; i++, k += nch) {
            out[k] = s[i];
        }
    }
    m_Rate = hz;
    m_Channels = nch;
    m_Bits = depth;
    m_Number = number;
    return blockSize;
}

void FlacFrames::decorrelate(int channelCode, int blockSize)
{
    int32_t* a = m_Chan[0].data();
    int32_t* b = channelCode >= 8 ? m_Chan[1].data() : nullptr;
    switch (channelCode) {
    case 8: // left, side: right = left - side
        for (int i = 0; i < blockSize; i++) {
            b[i] = wrap(u(a[i]) - u(b[i]));
        }
        break;
    case 9: // side, right: left = side + right
        for (int i = 0; i < blockSize; i++) {
            a[i] = wrap(u(a[i]) + u(b[i]));
        }
        break;
    case 10: // mid, side: the mid lost its lowest bit, which is the side's
        for (int i = 0; i < blockSize; i++) {
            const int32_t side = b[i];
            const int32_t mid = wrap((u(a[i]) << 1) | (u(side) & 1));
            a[i] = wrap(u(mid) + u(side)) >> 1;
            b[i] = wrap(u(mid) - u(side)) >> 1;
        }
        break;
    default:
        break;
    }
}

// One subframe of `n` samples at `depth` bits (RFC 9639 §9.2) into s.
void FlacFrames::subframe(int32_t* s, int n, int depth)
{
    if (readBits(1) != 0) {
        throw Bad{};
    }
    const int type = int(readBits(6));
    int wasted = 0;
    if (readBits(1) != 0) {
        wasted = readUnary() + 1;
        if (wasted >= depth) {
            throw Bad{};
        }
    }
    const int bps = depth - wasted;
    if (type == 0) {
        const int32_t v = readSigned(bps);
        for (int i = 0; i < n; i++) {
            s[i] = v;
        }
    } else if (type == 1) {
        for (int i = 0; i < n; i++) {
            s[i] = readSigned(bps);
        }
    } else if (type >= 8 && type <= 12) {
        fixed(s, n, bps, type - 8);
    } else if (type >= 32) {
        lpc(s, n, bps, type - 31);
    } else {
        throw Bad{}; // reserved
    }
    if (wasted > 0) {
        for (int i = 0; i < n; i++) {
            s[i] = wrap(u(s[i]) << wasted);
        }
    }
}

void FlacFrames::fixed(int32_t* s, int n, int bps, int order)
{
    if (order > n) {
        throw Bad{};
    }
    for (int i = 0; i < order; i++) {
        s[i] = readSigned(bps);
    }
    residual(s, n, order);
    switch (order) {
    case 1:
        for (int i = 1; i < n; i++) {
            s[i] = wrap(u(s[i]) + u(s[i - 1]));
        }
        break;
    case 2:
        for (int i = 2; i < n; i++) {
            s[i] = wrap(u(s[i]) + 2 * u(s[i - 1]) - u(s[i - 2]));
        }
        break;
    case 3:
        for (int i = 3; i < n; i++) {
            s[i] = wrap(u(s[i]) + 3 * u(s[i - 1]) - 3 * u(s[i - 2]) + u(s[i - 3]));
        }
        break;
    case 4:
        for (int i = 4; i < n; i++) {
            s[i] = wrap(u(s[i]) + 4 * u(s[i - 1]) - 6 * u(s[i - 2]) + 4 * u(s[i - 3]) - u(s[i - 4]));
        }
        break;
    default:
        break;
    }
}

void FlacFrames::lpc(int32_t* s, int n, int bps, int order)
{
    if (order > n) {
        throw Bad{};
    }
    for (int i = 0; i < order; i++) {
        s[i] = readSigned(bps);
    }
    const int precision = int(readBits(4)) + 1;
    if (precision == 16) {
        throw Bad{}; // reserved
    }
    const int shift = readSigned(5);
    if (shift < 0) {
        throw Bad{}; // RFC 9639: a negative shift is not allowed
    }
    for (int j = 0; j < order; j++) {
        m_Coef[j] = readSigned(precision);
    }
    residual(s, n, order);
    // A 25-bit sample times a 15-bit coefficient, 32 times over, needs 64 bits. Even
    // garbage (32-bit samples) stays within 32 * 2^46: no int64 overflow.
    for (int i = order; i < n; i++) {
        int64_t sum = 0;
        for (int j = 0, k = i - 1; j < order; j++, k--) {
            sum += int64_t(m_Coef[j]) * s[k];
        }
        s[i] = wrap(u(s[i]) + uint32_t(uint64_t(sum >> shift)));
    }
}

// The residual (RFC 9639 §9.2.7) into s[order..n).
void FlacFrames::residual(int32_t* s, int n, int order)
{
    const int method = int(readBits(2));
    if (method > 1) {
        throw Bad{}; // reserved
    }
    const int paramBits = method == 0 ? 4 : 5;
    const int escape = method == 0 ? 15 : 31;
    const int partitionOrder = int(readBits(4));
    const int partitions = 1 << partitionOrder;
    const int size = n >> partitionOrder;
    if ((n & (partitions - 1)) != 0 || size < order) {
        throw Bad{};
    }
    int i = order;
    for (int part = 0; part < partitions; part++) {
        const int stop = i + (part == 0 ? size - order : size);
        const int k = int(readBits(paramBits));
        if (k == escape) {
            const int width = int(readBits(5)); // then plain two's complement samples, maybe of 0 bits
            while (i < stop) {
                s[i++] = readSigned(width);
            }
        } else {
            while (i < stop) {
                s[i++] = readRice(k);
            }
        }
    }
}

int32_t FlacFrames::readRice(int k)
{
    const uint64_t q = uint64_t(readUnary());
    if (q > (uint64_t(0xffffffff) >> k)) {
        throw Bad{}; // folds to more than 32 bits
    }
    const uint64_t v = (q << k) | readBits(k);
    return wrap(uint32_t(v >> 1) ^ (0u - uint32_t(v & 1)));
}

// n bits (0-32) as an unsigned value.
uint32_t FlacFrames::readBits(int n)
{
    if (n == 0) {
        return 0;
    }
    if (m_Pos + n > m_End) {
        throw Bad{};
    }
    const int64_t at = m_Pos >> 3;
    const int skip = int(m_Pos & 7);
    const int bytes = (skip + n + 7) >> 3;
    uint64_t v = 0;
    for (int i = 0; i < bytes; i++) {
        v = (v << 8) | m_Buf[at + i];
    }
    m_Pos += n;
    return uint32_t((v >> (bytes * 8 - skip - n)) & (uint64_t(0xffffffff) >> (32 - n)));
}

// n bits (0-32), two's complement.
int32_t FlacFrames::readSigned(int n)
{
    if (n == 0) {
        return 0;
    }
    const uint32_t v = readBits(n);
    return wrap(v << (32 - n)) >> (32 - n);
}

// Zeros up to the next 1, which is consumed; returns how many zeros.
int FlacFrames::readUnary()
{
    int zeros = 0;
    while (m_Pos < m_End) {
        const int skip = int(m_Pos & 7);
        const unsigned rest = (unsigned(m_Buf[m_Pos >> 3]) << skip) & 0xff;
        if (rest != 0) {
            int lead = 0;
            while (!(rest & (0x80u >> lead))) {
                lead++;
            }
            m_Pos += lead + 1;
            return zeros + lead;
        }
        zeros += 8 - skip;
        m_Pos += 8 - skip;
    }
    throw Bad{};
}

} // namespace StrmQt
