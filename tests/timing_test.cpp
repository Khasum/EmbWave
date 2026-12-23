#include "timing.h"

#include <cmath>
#include <cstdio>

using namespace monitor;

namespace {
constexpr std::uint64_t ms = 1'000'000;
constexpr std::uint64_t sec = 1000 * ms;
bool near(double actual, double expected) { return std::abs(actual - expected) < 1e-6; }
} // namespace

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "%d: %s\n", __LINE__, #x); return 1; } } while (false)

int main() {
    TimingTracker tracker;
    auto s = tracker.observe(0, 0, 1000, 0, true);
    CHECK(!s.device.count && !s.arrival.count && !s.spanSec && s.clockSamples == 1);
    CHECK(std::isnan(s.device.meanMs) && std::isnan(s.arrival.p95Ms) && std::isnan(s.device.maxMs));
    CHECK(std::isnan(s.driftPpm) && std::isnan(s.driftMadPpm));

    // A delayed first frame after startup changes arrival jitter, not the
    // actual acquisition interval. The next frame restores the old phase.
    s = tracker.observe(sec, 1200 * ms, 1000, 0);
    CHECK(s.device.count == 1 && s.device.meanMs == 1000 && s.device.maxMs == 0);
    CHECK(s.arrival.count == 1 && s.arrival.meanMs == 1200 && s.arrival.p95Ms == 200);
    for (int i = 2; i < 30; ++i) s = tracker.observe(i * sec, i * sec, 1000, 0);
    CHECK(s.arrival.meanMs == 1000 && s.arrival.maxMs == 200 && s.arrival.p95Ms == 200);
    CHECK(std::isnan(s.driftPpm) && s.spanSec == 29);
    s = tracker.observe(30 * sec, 30 * sec, 1000, 0);
    CHECK(near(s.driftPpm, 0) && near(s.driftMadPpm, 0));
    for (int i = 31; i <= 60; ++i) s = tracker.observe(i * sec, i * sec, 1000, 0);
    CHECK(s.arrival.p95Ms == 0 && s.arrival.maxMs == 200);
    for (int i = 61; i <= 500; ++i) s = tracker.observe(i * sec, i * sec, 1000, 0);
    CHECK(s.arrival.maxMs == 0 && s.arrival.count == 60 && s.device.count == 60);
    CHECK(s.spanSec == 120 && s.clockSamples == 121 && near(s.driftPpm, 0));
    CHECK(std::isnan(s.monoVsRawPpm) && std::isnan(s.rawVsPcPpm));

    // A long arrival and a same-timestamp delivery from the buffered stream.
    s = tracker.observe(501 * sec, 502 * sec, 1000, 0);
    CHECK(s.arrivalGaps == 1 && !s.deviceGaps && !s.bursts && std::isnan(s.driftPpm));
    s = tracker.observe(502 * sec, 502 * sec, 1000, 0);
    CHECK(s.bursts == 1 && s.arrival.maxMs == 1000 && s.arrival.meanMs == 1000);
    CHECK(s.clockSamples == 1 && !s.resets && s.device.maxMs == 0);

    // Even when the observed period is short enough to look normal, respect
    // the collector's cumulative skip counter. Never multiply gap events by
    // the number of skipped slots.
    s = tracker.observe(503 * sec, 503 * sec, 1000, 2);
    CHECK(s.deviceGaps == 1 && s.clockSamples == 1);
    s = tracker.observe(504 * sec + 500 * ms, 504 * sec + 500 * ms, 1000, 2);
    CHECK(s.deviceGaps == 2 && s.arrivalGaps == 2 && s.clockSamples == 1);
    s = tracker.observe(505 * sec, 505 * sec, 1000, 2);
    CHECK(s.bursts == 1 && s.clockSamples == 2);
    s = tracker.observe(510 * sec, 510 * sec, 1000, 6);
    CHECK(s.deviceGaps == 3 && s.device.maxMs == 4000 && s.device.p95Ms == 0);
    CHECK(s.arrivalGaps == 3 && s.arrival.maxMs == 4000 && s.arrival.p95Ms == 500);

    // Baseline discontinuities drop both windows, retaining session counters.
    s = tracker.observe(509 * sec, 511 * sec, 1000, 6);
    CHECK(s.resets == 1 && !s.device.count && !s.arrival.count && s.deviceGaps == 3);
    s = tracker.observe(510 * sec, 510 * sec, 1000, 6);
    CHECK(s.resets == 2 && s.clockSamples == 1 && s.bursts == 1);
    s = tracker.observe(511 * sec, 511 * sec, 1000, 0);
    CHECK(s.resets == 3 && std::isnan(s.device.maxMs));
    s = tracker.observe(sec, sec, 1000, 0, true);
    CHECK(!s.deviceGaps && !s.arrivalGaps && !s.bursts && !s.resets && !s.device.count);

    // Device clock ahead by 2.68%. Epochs differ by > 2^63 ns and the last
    // packet is 250 ms late. A first/last estimator would be biased.
    constexpr std::uint64_t epoch = 17'000'000'000'000'000'000ULL;
    for (int i = 0; i <= 200; ++i) {
        s = tracker.observe(epoch + i * 1'026'800'000ULL, i * sec + (i == 200 ? 250 * ms : 0),
                            1000, 0, i == 0);
    }
    CHECK(near(s.driftPpm, 26'800) && near(s.driftMadPpm, 0));
    CHECK(near(s.device.meanMs, 1026.8) && near(s.device.maxMs, 26.8) && near(s.device.p95Ms, 26.8));
    CHECK(s.arrival.maxMs == 250 && s.arrival.p95Ms == 0);
    // A changed target period also starts from a fresh baseline.
    s = tracker.observe(0, epoch, 500, 0);
    CHECK(!s.arrival.count && std::isnan(s.driftPpm) && !s.spanSec);
    for (int i = 1; i <= 60; ++i) s = tracker.observe(i * 499 * ms, epoch + i * 500 * ms, 500, 0);
    CHECK(std::isnan(s.driftPpm) && near(s.spanSec, 29.94));
    s = tracker.observe(61 * 499 * ms, epoch + 61 * 500 * ms, 500, 0);
    CHECK(near(s.driftPpm, -2000) && s.device.p95Ms == 1 && s.arrival.p95Ms == 0);
    tracker.reset();
    for (int i = 0; i <= 6; ++i) s = tracker.observe(i * 5 * sec, i * 5 * sec, 5000, 0);
    CHECK(s.clockSamples == 7 && s.spanSec == 30 && near(s.driftPpm, 0));
    // Three 20-second pairs with device deltas 19.99, 20.00 and 20.01 s.
    // Both medians and the dispersion must use only the current run.
    for (int i = 0; i <= 6; ++i) {
        const auto d = sec + i * 5 * sec + (i == 6 ? 10 * ms : 0) - (i == 4 ? 10 * ms : 0);
        s = tracker.observe(d, epoch + i * 5 * sec, 5000, 0, i == 0);
    }
    CHECK(near(s.driftPpm, 0) && near(s.driftMadPpm, 500));
    // A full-period skip invalidates that estimate even when the PC
    // keeps receiving buffered samples at the target cadence.
    s = tracker.observe(41 * sec, epoch + 35 * sec, 5000, 1);
    CHECK(s.deviceGaps == 1 && !s.arrivalGaps && s.clockSamples == 1);
    CHECK(std::isnan(s.driftPpm) && std::isnan(s.driftMadPpm));
    s = tracker.observe(0, 0, 0, 0);
    CHECK(!s.device.count && !s.clockSamples && std::isnan(s.driftPpm));

    // Compare three independent epochs. Device MONOTONIC runs 1000 ppm
    // ahead of RAW, which itself runs 2% ahead of the receiving PC.
    const auto sample = [&](int i, std::uint64_t raw) {
        return tracker.observe(epoch + i * 1'021'020'000ULL, i * sec, 1000, 0, i == 0, raw);
    };
    const auto raw = [](int i) { return sec + i * 1020 * ms; };
    for (int i = 0; i <= 30; ++i) s = sample(i, raw(i));
    CHECK(near(s.driftPpm, 21'020) && near(s.monoVsRawPpm, 1000) && near(s.rawVsPcPpm, 20'000));
    s = sample(31, 0);
    CHECK(std::isnan(s.monoVsRawPpm) && std::isnan(s.rawVsPcPpm) && near(s.driftPpm, 21'020));
    for (int i = 32; i <= 151; ++i) s = sample(i, raw(i));
    CHECK(std::isnan(s.rawVsPcPpm) && !s.resets);
    s = sample(152, raw(152));
    CHECK(near(s.monoVsRawPpm, 1000) && near(s.rawVsPcPpm, 20'000));
    s = sample(153, raw(151));
    CHECK(std::isnan(s.monoVsRawPpm) && std::isnan(s.rawVsPcPpm) && near(s.driftPpm, 21'020));
    for (int i = 0; i <= 30; ++i) s = sample(i, raw(i));
    CHECK(near(s.monoVsRawPpm, 1000) && near(s.rawVsPcPpm, 20'000));
    s = tracker.observe(40 * sec, 40 * sec, 1000, 0, true);
    CHECK(std::isnan(s.monoVsRawPpm) && std::isnan(s.rawVsPcPpm));
    return 0;
}
