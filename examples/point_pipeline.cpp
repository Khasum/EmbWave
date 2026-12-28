// Select the store in publish_frame and compare ew-parse and ew-send.
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <pthread.h>
#include <thread>
#include <unistd.h>

volatile std::uint64_t parsed_count = 0;
volatile std::uint64_t sent_count = 0;

// One instruction shared by both stages, with one writer per counter.
extern "C" __attribute__((noinline))
void publish_frame(volatile std::uint64_t &counter, std::uint64_t frame_id) {
    counter = frame_id;
}

namespace {
using namespace std::chrono_literals;

// --controlled makes the test independent of SSH latency and scheduler jitter.
// In normal mode the example runs continuously without a control channel.
struct Stage {
    const char *name;
    volatile std::uint64_t &counter;
    std::chrono::milliseconds period;
    std::mutex mutex{};
    std::condition_variable changed{};
    bool ready = false, pending = false, stop = false;

    void run(bool controlled) {
        if (pthread_setname_np(pthread_self(), name) != 0) std::terminate();
        std::uint64_t id = 0;
        if (!controlled) {
            for (;;) {
                publish_frame(counter, ++id);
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
                publish_frame(counter, ++id);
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
    bool burst() {
        std::unique_lock<std::mutex> lock(mutex);
        if (stop) return false;
        pending = true;
        changed.notify_one();
        changed.wait(lock, [&]{ return !pending; });
        return true;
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
    Stage parse{"ew-parse", parsed_count, 5ms};
    Stage send{"ew-send", sent_count, 20ms};
    std::thread parser(&Stage::run, &parse, controlled);
    std::thread sender(&Stage::run, &send, controlled);
    if (controlled) {
        parse.waitReady();
        send.waitReady();
        std::puts("ready");
        std::fflush(stdout);
        char command[64];
        while (std::fgets(command, sizeof(command), stdin)) {
            if (std::strcmp(command, "parse\n") == 0) {
                if (!parse.burst()) break;
            } else if (std::strcmp(command, "send\n") == 0) {
                if (!send.burst()) break;
            } else if (std::strcmp(command, "end-parse\n") == 0 && parser.joinable()) {
                parse.finish();
                parser.join();
            } else if (std::strcmp(command, "reexec\n") == 0) {
                // Keep PID, start ticks and executable identity; replace the mm.
                execl("/proc/self/exe", "point-pipeline", "--controlled", nullptr);
                _exit(1);
            } else break;
            std::printf("%llu %llu\n", static_cast<unsigned long long>(parsed_count),
                        static_cast<unsigned long long>(sent_count));
            std::fflush(stdout);
        }
        parse.finish();
        send.finish();
    }
    if (parser.joinable()) parser.join();
    sender.join();
}
