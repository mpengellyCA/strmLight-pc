#pragma once

#include <QtGlobal>

#include <cmath>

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

    // Java's polar method, pairs and all.
    double nextGaussian()
    {
        if (m_HaveNextGaussian) {
            m_HaveNextGaussian = false;
            return m_NextGaussian;
        }
        double v1, v2, s;
        do {
            v1 = 2 * nextDouble() - 1;
            v2 = 2 * nextDouble() - 1;
            s = v1 * v1 + v2 * v2;
        } while (s >= 1 || s == 0);
        const double multiplier = std::sqrt(-2 * std::log(s) / s);
        m_NextGaussian = v2 * multiplier;
        m_HaveNextGaussian = true;
        return v1 * multiplier;
    }

private:
    static constexpr quint64 kMask = (1ULL << 48) - 1;

    int next(int bits)
    {
        m_Seed = (m_Seed * 0x5DEECE66DULL + 0xBULL) & kMask;
        return int(qint64(m_Seed) >> (48 - bits));
    }

    quint64 m_Seed;
    double m_NextGaussian = 0;
    bool m_HaveNextGaussian = false;
};
