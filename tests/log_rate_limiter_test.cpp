// LogRateLimiter: at most N lines in each one-second window, and the count of
// the rest, reported once.
#include "media/LogRateLimiter.h"

#include <chrono>
#include <iostream>
#include <string>

using moq2ts::LogRateLimiter;
using namespace std::chrono_literals;

namespace {

bool expect(bool cond, const std::string& msg) {
    if (!cond) {
        std::cerr << "FAIL: " << msg << "\n";
    }
    return cond;
}

} // namespace

int main() {
    bool ok = true;
    const auto t0 = LogRateLimiter::Clock::now();

    // A burst of 100 in one instant: 5 print, 95 are counted.
    LogRateLimiter limiter(5);
    int allowed = 0;
    int reported = 0;
    for (int i = 0; i < 100; ++i) {
        int dropped = 0;
        allowed += limiter.allow(t0 + std::chrono::milliseconds(i), dropped) ? 1 : 0;
        reported += dropped;
    }
    ok &= expect(allowed == 5 && reported == 0, "burst: 5 of 100 print, nothing reported yet");
    ok &= expect(limiter.takeEnded(t0 + 500ms) == 0, "burst: no summary before the second ends");

    // The next line, a second later, reports the 95 and prints.
    int dropped = 0;
    ok &= expect(limiter.allow(t0 + 1100ms, dropped) && dropped == 95, "next second: 95 reported, the line prints");
    ok &= expect(limiter.takeEnded(t0 + 3s) == 0, "next second: nothing left to report");

    // Without a further line, takeEnded reports the dropped count once.
    LogRateLimiter quiet(5);
    for (int i = 0; i < 12; ++i) {
        quiet.allow(t0 + std::chrono::milliseconds(i), dropped);
    }
    ok &= expect(quiet.takeEnded(t0 + 1s) == 7 && quiet.takeEnded(t0 + 2s) == 0, "takeEnded: 7 reported once");
    ok &= expect(quiet.allow(t0 + 2s, dropped) && dropped == 0, "takeEnded: not reported again by the next line");

    // A steady 3 lines a second all print.
    LogRateLimiter steady(5);
    int steadyAllowed = 0;
    for (int i = 0; i < 30; ++i) {
        steadyAllowed += steady.allow(t0 + std::chrono::milliseconds(i * 333), dropped) ? 1 : 0;
    }
    ok &= expect(steadyAllowed == 30, "3 lines a second all print");

    if (!ok) {
        return 1;
    }
    std::cout << "log rate limiter tests passed\n";
    return 0;
}
