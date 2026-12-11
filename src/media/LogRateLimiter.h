#pragma once

#include <chrono>
#include <mutex>

namespace moq2ts {

// At most perSecond lines in each one-second window; the rest are counted, so
// that one summary line can say how many were dropped. Thread-safe.
class LogRateLimiter {
public:
    using Clock = std::chrono::steady_clock;

    explicit LogRateLimiter(int perSecond) : m_perSecond(perSecond) {}

    // Whether a line may print at now. When now opens a new window after one
    // that dropped lines, suppressed gets their count, to report first.
    bool allow(Clock::time_point now, int& suppressed) {
        std::lock_guard<std::mutex> lock(m_mutex);
        suppressed = 0;
        if (now - m_windowStart >= std::chrono::seconds(1)) {
            suppressed = m_suppressed;
            m_windowStart = now;
            m_count = 0;
            m_suppressed = 0;
        }
        if (m_count < m_perSecond) {
            ++m_count;
            return true;
        }
        ++m_suppressed;
        return false;
    }

    // The count of lines dropped in a window that has ended by now, once; 0
    // when none. Lets a summary print although no further line comes.
    int takeEnded(Clock::time_point now) {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_suppressed == 0 || now - m_windowStart < std::chrono::seconds(1)) {
            return 0;
        }
        const int suppressed = m_suppressed;
        m_suppressed = 0;
        return suppressed;
    }

private:
    std::mutex m_mutex;
    const int m_perSecond;
    Clock::time_point m_windowStart{};
    int m_count = 0;
    int m_suppressed = 0;
};

} // namespace moq2ts
