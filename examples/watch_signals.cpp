// Standalone C++17 signal generator. Build with debug information, e.g.
// c++ -std=c++17 -O2 -g -fPIE -pie watch_signals.cpp -o watch-signals
#include <chrono>
#include <cmath>
#include <cstdint>
#include <thread>

enum class Phase : std::uint8_t { Rising = 1, Falling = 2 };

struct Telemetry {
    float temperature;
    std::int16_t channels[3];
    bool gate;
    Phase phase;
};

volatile double wave_sine = 0;
volatile float wave_triangle = 0;
volatile std::uint64_t frame_count = 0;
volatile Telemetry telemetry{37.25f, {-1234, 0, 2047}, false, Phase::Rising};
static volatile std::int32_t bias = -70001;
namespace sensor {
volatile std::uint64_t serial = 0xfedcba9876543210ULL;
}

int main() {
    using namespace std::chrono;
    const auto start = steady_clock::now();
    for (;;) {
        const double t = duration<double>(steady_clock::now() - start).count();
        const double phase = std::fmod(t, 1.0);
        wave_sine = std::sin(6.283185307179586 * t);
        wave_triangle = static_cast<float>(1.0 - 4.0 * std::abs(phase - 0.5));
        telemetry.channels[1] = static_cast<std::int16_t>(phase * 2048);
        telemetry.gate = phase < 0.5;
        telemetry.phase = telemetry.gate ? Phase::Rising : Phase::Falling;
        ++frame_count;
        std::this_thread::sleep_for(milliseconds(5));
    }
}
