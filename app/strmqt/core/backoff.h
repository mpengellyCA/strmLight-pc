#pragma once

namespace StrmQt {

// The wait before each reconnect attempt after the stream ends unexpectedly.
class Backoff
{
public:
    static constexpr long long kDelaysMs[] = {1000, 2000, 4000, 8000, 15000, 30000};
    static constexpr int kMaxAttempts = 6;

    // A stream that stayed up this long counts as a success: the next
    // failure starts over.
    static constexpr long long kStableStreamMs = 30000;

    // The delay before the next attempt, or -1 when it is time to give up.
    long long nextDelayMs()
    {
        if (m_Failures >= kMaxAttempts) {
            return -1;
        }
        return kDelaysMs[m_Failures++];
    }

    int attempt() const { return m_Failures; }
    int maxAttempts() const { return kMaxAttempts; }
    void reset() { m_Failures = 0; }

private:
    int m_Failures = 0;
};

}
