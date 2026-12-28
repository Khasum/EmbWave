// At the counter store, inspect frame_id, residual and velocity together.
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <pthread.h>
#include <thread>

namespace {
using namespace std::chrono_literals;
constexpr std::uint64_t firstId = (1ULL << 53) + 1;

// Keep the caller's stack frame live across an ordinary function call.
// A leaf function may place its locals below SP on x86_64.
__attribute__((noinline))
bool valid(const volatile std::int32_t &residual, const volatile float &velocity) {
    return residual * 0.25f == velocity;
}
} // namespace

extern "C" __attribute__((noinline))
void publish_snapshot(volatile std::uint64_t &counter, std::uint64_t frame_id) {
    volatile std::int32_t residual = std::int32_t(frame_id & 255) - 128;
    volatile float velocity = residual * 0.25f;
    volatile std::uint16_t echoes[2] = {1, 2};
    counter = frame_id;
    if (!valid(residual, velocity) || echoes[0] != 1) std::terminate();
}

namespace {
struct Stage {
    const char *name;
    std::chrono::milliseconds period;
    volatile std::uint64_t last = firstId - 1;
    std::mutex mutex{};
    std::condition_variable changed{};
    bool ready = false, pending = false, stop = false;

    void run(bool controlled) {
        if (pthread_setname_np(pthread_self(), name) != 0) std::terminate();
        auto id = firstId;
        if (!controlled) {
            for (;;) {
                publish_snapshot(last, id++);
                std::this_thread::sleep_for(period);
            }
        }
        std::unique_lock<std::mutex> lock(mutex);
        ready = true;
        changed.notify_one();
        for (;;) {
            changed.wait(lock, [&]{ return pending || stop; });
            if (stop) return;
            lock.unlock();
            for (int i = 0; i < 1000; ++i) {
                publish_snapshot(last, id++);
                std::this_thread::sleep_for(250us);
            }
            lock.lock();
            pending = false;
            changed.notify_one();
        }
    }
    void waitReady() {
        std::unique_lock<std::mutex> lock(mutex);
        changed.wait(lock, [&]{ return ready; });
    }
    void burst() {
        std::unique_lock<std::mutex> lock(mutex);
        pending = true;
        changed.notify_one();
        changed.wait(lock, [&]{ return !pending; });
    }
    void finish() {
        std::lock_guard<std::mutex> lock(mutex);
        stop = true;
        changed.notify_one();
    }
};
} // namespace

int main(int argc, char **argv) {
    const bool controlled = argc == 2 && std::strcmp(argv[1], "--controlled") == 0;
    if (!controlled && argc != 1) return 2;
    Stage parse{"ew-parse", 5ms};
    Stage send{"ew-send", 20ms};
    std::thread parser(&Stage::run, &parse, controlled);
    std::thread sender(&Stage::run, &send, controlled);
    if (controlled) {
        parse.waitReady();
        send.waitReady();
        std::puts("ready");
        std::fflush(stdout);
        char command[64];
        while (std::fgets(command, sizeof(command), stdin)) {
            if (std::strcmp(command, "parse\n") == 0) parse.burst();
            else if (std::strcmp(command, "send\n") == 0) send.burst();
            else break;
            std::printf("%llu %llu\n", static_cast<unsigned long long>(parse.last),
                        static_cast<unsigned long long>(send.last));
            std::fflush(stdout);
        }
        parse.finish();
        send.finish();
    }
    parser.join();
    sender.join();
}
