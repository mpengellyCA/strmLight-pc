#pragma once

#include <QtGlobal>

// java.util.Random, so ported tests draw the Android tests' own numbers.
class JavaRandom
{
public:
    explicit JavaRandom(qint64 seed) : m_Seed((quint64(seed) ^ 0x5DEECE66DULL) & kMask) {}

    int nextInt(int bound)
    {
        if ((bound & -bound) == bound) {
            return int((qint64(bound) * qint64(next(31))) >> 31);
        }
        int bits, val;
        do {
            bits = next(31);
            val = bits % bound;
        } while (int(uint32_t(bits) - uint32_t(val) + uint32_t(bound - 1)) < 0); // Java's int wrap
        return val;
    }

    double nextDouble() { return double((qint64(next(26)) << 27) + next(27)) * 0x1.0p-53; }

private:
    static constexpr quint64 kMask = (1ULL << 48) - 1;

    int next(int bits)
    {
        m_Seed = (m_Seed * 0x5DEECE66DULL + 0xBULL) & kMask;
        return int(qint64(m_Seed) >> (48 - bits));
    }

    quint64 m_Seed;
};
