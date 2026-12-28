// Both workers pass through both stores. Pick either line on either thread.
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <mutex>
#include <pthread.h>
#include <thread>

namespace {
using namespace std::chrono_literals;

// Keep stack variables above SP on x86_64, even in optimized builds.
__attribute__((noinline))
bool valid(const volatile std::int32_t &residual, const volatile float &velocity) {
    return velocity == residual * 0.25f;
}
} // namespace

extern "C" __attribute__((noinline))
void parse_frame(volatile std::uint64_t &parsed, std::uint64_t frame_id) {
    volatile std::int32_t residual = std::int32_t(frame_id & 255) - 128;
    volatile float velocity = residual * 0.25f;
    parsed = frame_id;
    if (!valid(residual, velocity)) std::terminate();
}

extern "C" __attribute__((noinline))
void send_frame(volatile std::uint64_t &sent, std::uint64_t frame_id) {
    volatile std::int32_t residual = 127 - std::int32_t(frame_id & 255);
    volatile float velocity = residual * 0.25f;
    sent = frame_id;
    if (!valid(residual, velocity)) std::terminate();
}

namespace {
struct Worker {
    const char *name;
    std::chrono::milliseconds period;
    std::uint64_t last;
    volatile std::uint64_t parsed = 0, sent = 0;
    std::mutex mutex{};
    std::condition_variable changed{};
    bool ready = false, pending = false, stop = false;

    void frame() {
        ++last;
        parse_frame(parsed, last);
        send_frame(sent, last);
        if (parsed != last || sent != last) std::terminate();
    }

    void run(bool controlled) {
        if (pthread_setname_np(pthread_self(), name) != 0) std::terminate();
        if (!controlled) {
            for (;;) {
                frame();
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
                frame();
                std::this_thread::sleep_for(250us);
            }
            lock.lock();
            pending = false;
            changed.notify_one();
        }
    }
    void waitIdle() {
        std::unique_lock<std::mutex> lock(mutex);
        changed.wait(lock, [&]{ return ready && !pending; });
    }
    void trigger() {
        std::lock_guard<std::mutex> lock(mutex);
        pending = true;
        changed.notify_one();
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
    // Disjoint starting values reveal cross-thread mixups in the test.
    Worker parse{"ew-parse", 5ms, 1000000};
    Worker send{"ew-send", 20ms, 2000000};
    std::thread parser(&Worker::run, &parse, controlled);
    std::thread sender(&Worker::run, &send, controlled);
    if (controlled) {
        parse.waitIdle();
        send.waitIdle();
        std::puts("ready");
        std::fflush(stdout);
        char command[64];
        while (std::fgets(command, sizeof(command), stdin)) {
            if (!std::strcmp(command, "both\n") && parser.joinable()) {
                parse.trigger();
                send.trigger();
                parse.waitIdle();
                send.waitIdle();
            } else if (!std::strcmp(command, "end-parse\n") && parser.joinable()) {
                parse.finish();
                parser.join();
            } else if (!std::strcmp(command, "send\n")) {
                send.trigger();
                send.waitIdle();
            } else break;
            std::printf("%llu %llu\n", static_cast<unsigned long long>(parse.last),
                        static_cast<unsigned long long>(send.last));
            std::fflush(stdout);
        }
        parse.finish();
        send.finish();
    }
    if (parser.joinable()) parser.join();
    sender.join();
}
