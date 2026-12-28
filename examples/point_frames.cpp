// Observe the four stores on ew-recv (A, B), ew-algo (C) and ew-send (D).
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

constexpr std::uint32_t points(std::uint64_t id) { return 2048 + id % 23; }
constexpr std::uint32_t workUs(std::uint64_t id) { return 60 + id % 40; }

// Keep the snapshot fields in addressable stack slots, including on x86_64.
__attribute__((noinline))
void verify(const volatile std::uint32_t &count, std::uint64_t id) {
    if (count != points(id)) std::terminate();
}
} // namespace

// Keep distinct instruction addresses even when GCC detects identical bodies.
extern "C" __attribute__((noinline, no_icf))
void receive_frame(volatile std::uint64_t &received, std::uint64_t frame_id) {
    volatile std::uint32_t point_count = points(frame_id);
    received = frame_id;
    verify(point_count, frame_id);
}

extern "C" __attribute__((noinline, no_icf))
void parse_frame(volatile std::uint64_t &parsed, std::uint64_t frame_id) {
    volatile std::uint32_t point_count = points(frame_id);
    parsed = frame_id;
    verify(point_count, frame_id);
}

extern "C" __attribute__((noinline, no_icf))
void process_frame(volatile std::uint64_t &processed, std::uint64_t frame_id) {
    volatile std::uint32_t point_count = points(frame_id);
    // Simulated work request in microseconds, separate from measured B-to-C time.
    volatile std::uint32_t process_time = workUs(frame_id);
    volatile float target_speed = static_cast<float>(frame_id & 63) * 0.25f;
    processed = frame_id;
    verify(point_count, frame_id);
    if (process_time != workUs(frame_id) || target_speed < 0) std::terminate();
}

extern "C" __attribute__((noinline, no_icf))
void send_frame(volatile std::uint64_t &sent, std::uint64_t frame_id) {
    volatile std::uint32_t point_count = points(frame_id);
    sent = frame_id;
    verify(point_count, frame_id);
}

namespace {
// One frame in flight. The next worker receives the ID stored by its predecessor.
struct Pipeline {
    enum Stage { idle, receive, process, send, stop };
    std::mutex mutex;
    std::condition_variable changed;
    Stage next = idle;
    unsigned ready = 0;
    std::uint64_t current = 0;

    void worker(Stage stage, const char *name, Stage successor) {
        if (pthread_setname_np(pthread_self(), name) != 0) std::terminate();
        std::unique_lock<std::mutex> lock(mutex);
        ++ready;
        changed.notify_all();
        for (;;) {
            changed.wait(lock, [&]{ return next == stage || next == stop; });
            if (next == stop) return;
            const auto id = current;
            lock.unlock();
            volatile std::uint64_t output = 0;
            if (stage == receive) {
                receive_frame(output, id);
                std::this_thread::sleep_for(32us);
                parse_frame(output, output);
            } else if (stage == process) {
                std::this_thread::sleep_for(std::chrono::microseconds(workUs(id)));
                process_frame(output, id);
            } else {
                std::this_thread::sleep_for(15us);
                send_frame(output, id);
            }
            if (output != id) std::terminate();
            lock.lock();
            current = output;
            next = successor;
            changed.notify_all();
        }
    }

    void advance(Stage stage, std::uint64_t id = 0) {
        std::unique_lock<std::mutex> lock(mutex);
        changed.wait(lock, [&]{ return ready == 3; });
        current = id;
        next = stage;
        changed.notify_all();
        if (stage != stop) changed.wait(lock, [&]{ return next == idle; });
    }
};
} // namespace

int main(int argc, char **argv) {
    const bool controlled = argc == 2 && std::strcmp(argv[1], "--controlled") == 0;
    if (!controlled && argc != 1) return 2;
    Pipeline pipe;
    std::thread receiver(&Pipeline::worker, &pipe, Pipeline::receive, "ew-recv", Pipeline::process);
    std::thread algorithm(&Pipeline::worker, &pipe, Pipeline::process, "ew-algo", Pipeline::send);
    std::thread sender(&Pipeline::worker, &pipe, Pipeline::send, "ew-send", Pipeline::idle);
    if (!controlled) {
        for (std::uint64_t id = 18425;; ++id) {
            const auto start = std::chrono::steady_clock::now();
            pipe.advance(Pipeline::receive, id);
            std::this_thread::sleep_until(start + 10ms);
        }
    }

    pipe.advance(Pipeline::idle);
    std::puts("ready");
    std::fflush(stdout);
    char command[32];
    while (std::fgets(command, sizeof(command), stdin) && !std::strcmp(command, "frames\n")) {
        for (std::uint64_t id = 18425; id < 19425; ++id) pipe.advance(Pipeline::receive, id);
        std::puts("done");
        std::fflush(stdout);
    }
    pipe.advance(Pipeline::stop);
    receiver.join();
    algorithm.join();
    sender.join();
}
