#include "timing.h"

#include <algorithm>
#include <cmath>

namespace monitor {
namespace {

struct PeriodWindow {
    std::array<double, TimingTracker::periodWindow> errors;
    double total = 0;
    int count = 0;

    void add(std::uint64_t ns, int targetMs) {
        const double ms = ns / 1e6;
        total += ms;
        errors[count++] = std::abs(ms - targetMs);
    }
    PeriodStats result() {
        if (!count) return {};
        std::sort(errors.begin(), errors.begin() + count);
        const int rank = (95 * count + 99) / 100;
        return {count, total / count, errors[rank - 1], errors[count - 1]};
    }
};

double median(double *values, int count) {
    std::sort(values, values + count);
    return (values[(count - 1) / 2] + values[count / 2]) / 2;
}

} // namespace

void TimingTracker::reset() {
    next_ = size_ = continuous_ = intervalMs_ = 0;
    skipped_ = 0;
    stats_ = {};
}

const TimingTracker::Stamp &TimingTracker::ago(int steps) const {
    return samples_[(next_ + clockWindow - 1 - steps) % clockWindow];
}

TimingStats TimingTracker::observe(std::uint64_t deviceNs, std::uint64_t receivedNs,
                                   int intervalMs, std::uint64_t skippedIntervals,
                                   bool newSession, std::uint64_t rawNs) {
    if (newSession || intervalMs != intervalMs_) reset();
    if (intervalMs <= 0) return stats_;
    intervalMs_ = intervalMs;

    if (size_) {
        const auto &prev = ago(0);
        if (deviceNs <= prev.device || receivedNs < prev.arrival || skippedIntervals < skipped_) {
            // Do not subtract unrelated epochs or treat a counter reset as loss.
            ++stats_.resets;
            size_ = continuous_ = 0;
        } else {
            const auto d = deviceNs - prev.device;
            const auto a = receivedNs - prev.arrival;
            const auto half = std::uint64_t(intervalMs) * 500'000;
            const bool deviceGap = d >= 3 * half || skippedIntervals > skipped_;
            const bool arrivalGap = a >= 3 * half;
            const bool burst = a < half;
            stats_.deviceGaps += deviceGap;
            stats_.arrivalGaps += arrivalGap;
            stats_.bursts += burst;
            // Keep these intervals in the jitter statistics, but do not
            // estimate clock rate across a pause or delivery of a backlog.
            if (deviceGap || arrivalGap || burst || d < half) continuous_ = 0;
        }
    }
    skipped_ = skippedIntervals;
    samples_[next_] = {deviceNs, receivedNs, rawNs};
    next_ = (next_ + 1) % clockWindow;
    size_ = std::min(size_ + 1, clockWindow);
    continuous_ = std::min(continuous_ + 1, clockWindow);

    PeriodWindow device, arrival;
    for (int i = 1; i < size_ && i <= periodWindow; ++i) {
        const auto &older = ago(i);
        const auto &newer = ago(i - 1);
        device.add(newer.device - older.device, intervalMs);
        arrival.add(newer.arrival - older.arrival, intervalMs);
    }
    stats_.device = device.result();
    stats_.arrival = arrival.result();
    updateClock();
    return stats_;
}

void TimingTracker::updateClock() {
    stats_.driftPpm = stats_.driftMadPpm = std::numeric_limits<double>::quiet_NaN();
    stats_.monoVsRawPpm = stats_.rawVsPcPpm = std::numeric_limits<double>::quiet_NaN();
    stats_.clockSamples = continuous_;
    const auto &first = ago(continuous_ - 1);
    const auto &last = ago(0);
    stats_.spanSec = std::min(last.device - first.device, last.arrival - first.arrival) / 1e9;
    if (continuous_ < minClockSamples || stats_.spanSec < minClockSeconds) return;

    // Pair the first half with the second, skipping the middle point for
    // odd counts. A single delayed packet affects at most one slope. Median
    // and MAD resist isolated spikes without a quadratic pairwise fit.
    std::array<double, clockWindow / 2> slopes;
    const int count = continuous_ / 2;
    const auto rate = [&](auto numerator, auto denominator) {
        for (int i = 0; i < count; ++i) {
            const auto &older = ago(i + continuous_ - count);
            const auto &newer = ago(i);
            const auto d = newer.*numerator - older.*numerator;
            const auto a = newer.*denominator - older.*denominator;
            slopes[i] = (double(d) / double(a) - 1.) * 1e6;
        }
        return median(slopes.data(), count);
    };
    stats_.driftPpm = rate(&Stamp::device, &Stamp::arrival);
    for (int i = 0; i < count; ++i)
        slopes[i] = std::abs(slopes[i] - stats_.driftPpm);
    stats_.driftMadPpm = median(slopes.data(), count);
    // A missing or interrupted RAW clock must never affect the main estimate.
    // Avoid mixing a shorter, biased RAW subset with the full time window.
    if (!first.raw) return;
    for (int i = 1; i < continuous_; ++i)
        if (ago(i - 1).raw <= ago(i).raw) return;
    stats_.monoVsRawPpm = rate(&Stamp::device, &Stamp::raw);
    stats_.rawVsPcPpm = rate(&Stamp::raw, &Stamp::arrival);
}

} // namespace monitor
