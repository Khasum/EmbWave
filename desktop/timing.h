#pragma once

#include <array>
#include <cstdint>
#include <limits>

namespace monitor {

// Mean interval, and nearest-rank P95 / maximum absolute error against
// the requested period. Intervals include delayed and batched frames.
struct PeriodStats {
    int count = 0;
    double meanMs = std::numeric_limits<double>::quiet_NaN();
    double p95Ms = std::numeric_limits<double>::quiet_NaN();
    double maxMs = std::numeric_limits<double>::quiet_NaN();
};

struct TimingStats {
    PeriodStats device, arrival;
    // Positive means device monotonic time advances faster than PC time.
    // The slope includes path-delay changes. It cannot recover a UTC offset.
    double driftPpm = std::numeric_limits<double>::quiet_NaN();
    double driftMadPpm = std::numeric_limits<double>::quiet_NaN();
    // Optional Linux CLOCK_MONOTONIC_RAW comparisons, over the same pairs.
    double monoVsRawPpm = std::numeric_limits<double>::quiet_NaN();
    double rawVsPcPpm = std::numeric_limits<double>::quiet_NaN();
    double spanSec = 0; // shorter of the two elapsed times
    int clockSamples = 0;
    // Session totals, counting affected intervals, not missing frames.
    std::uint64_t deviceGaps = 0, arrivalGaps = 0, bursts = 0, resets = 0;
};

// One tracker per collector session. Feed validated frames before GUI
// coalescing. The two clocks may have completely unrelated epochs.
class TimingTracker {
public:
    static constexpr int periodWindow = 60;
    static constexpr int clockWindow = 121;
    static constexpr int minClockSamples = 7;
    static constexpr int minClockSeconds = 30;

    TimingStats observe(std::uint64_t deviceNs, std::uint64_t receivedNs, int intervalMs,
                        std::uint64_t skippedIntervals, bool newSession = false,
                        std::uint64_t rawNs = 0);
    void reset();

private:
    struct Stamp {
        std::uint64_t device, arrival, raw;
    };
    std::array<Stamp, clockWindow> samples_{};
    int next_ = 0, size_ = 0, continuous_ = 0, intervalMs_ = 0;
    std::uint64_t skipped_ = 0;
    TimingStats stats_;

    const Stamp &ago(int steps) const;
    void updateClock();
};

} // namespace monitor
