#include "sampler.h"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>

#include <cerrno>
#include <charconv>
#include <cstdio>
#include <stdexcept>
#include <string_view>
#include <system_error>

namespace {

using namespace embwave;
volatile sig_atomic_t stopping = 0;

void stop(int) { stopping = 1; }

void handleSignals() {
    struct sigaction action{};
    sigemptyset(&action.sa_mask);
    action.sa_handler = stop;
    sigaction(SIGINT, &action, nullptr);
    sigaction(SIGTERM, &action, nullptr);
    sigaction(SIGHUP, &action, nullptr);
    action.sa_handler = SIG_IGN;
    sigaction(SIGPIPE, &action, nullptr);
}

constexpr char help[] =
    "Usage: embwave-collector [--format jsonl|protobuf] [--count N] [--interval-ms N]\n"
    "  Default: one JSON line. --count 0 runs until stopped or output closes.\n"
    "  Interval: 500..5000 ms (default 1000). The first sample establishes baselines.\n"
    "  Protobuf: uint32 big-endian length + embwave.v1.Snapshot, max 16 MiB.\n";

uint32_t number(std::string_view arg) {
    uint32_t value = 0;
    const auto end = arg.data() + arg.size();
    const auto result = std::from_chars(arg.data(), end, value);
    if (result.ec != std::errc{} || result.ptr != end)
        throw std::invalid_argument("expected an unsigned integer");
    return value;
}

// Wait against an absolute monotonic deadline. Check for a closed reader
// during the wait, even at the longest configured sampling interval.
bool waitUntil(uint64_t deadline) {
    while (!stopping) {
        const auto now = monotonicNs();
        if (now >= deadline) return true;
        pollfd out{STDOUT_FILENO, 0, 0};
        const auto ms = static_cast<int>((deadline - now + 999999) / 1000000);
        const int ready = poll(&out, 1, ms);
        if (ready < 0 && errno != EINTR) throw std::runtime_error("output poll failed");
        if (ready > 0 && (out.revents & (POLLHUP | POLLERR | POLLNVAL))) return false;
    }
    return false;
}

class Output {
    int flags_ = fcntl(STDOUT_FILENO, F_GETFL);
public:
    Output() {
        if (flags_ < 0 || fcntl(STDOUT_FILENO, F_SETFL, flags_ | O_NONBLOCK) < 0)
            throw std::runtime_error("cannot initialize stdout");
    }
    ~Output() { fcntl(STDOUT_FILENO, F_SETFL, flags_); }
    bool send(std::string_view frame) const {
        const auto deadline = monotonicNs() + 15000000000ULL;
        while (!frame.empty() && !stopping) {
            const auto n = write(STDOUT_FILENO, frame.data(), frame.size());
            if (n > 0) {
                frame.remove_prefix(static_cast<size_t>(n));
                continue;
            }
            if (n < 0 && errno == EPIPE) return false;
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                const auto now = monotonicNs();
                if (now >= deadline) throw std::runtime_error("output timeout after 15s");
                pollfd out{STDOUT_FILENO, POLLOUT, 0};
                const int result = poll(&out, 1, static_cast<int>((deadline - now + 999999) / 1000000));
                if (result < 0 && errno != EINTR) throw std::runtime_error("output poll failed");
                continue;
            }
            throw std::runtime_error("write to stdout failed");
        }
        return !stopping;
    }
};

int run(int argc, char** argv) {
    uint32_t interval_ms = 1000, count = 1;
    Format format = Format::JsonLines;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--help" || arg == "-h") { std::fputs(help, stdout); return 0; }
        if (arg == "--version") { std::puts("embwave-collector " EMBWAVE_VERSION); return 0; }
        if (++i >= argc) throw std::invalid_argument("unknown option or missing value");
        const std::string_view value = argv[i];
        if (arg == "--count") count = number(value);
        else if (arg == "--interval-ms") interval_ms = number(value);
        else if (arg == "--format" && value == "protobuf") format = Format::Protobuf;
        else if (arg == "--format" && value == "jsonl") format = Format::JsonLines;
        else throw std::invalid_argument("unknown option or format");
    }
    if (interval_ms < 500 || interval_ms > 5000)
        throw std::invalid_argument("interval must be 500..5000 ms");
    if (format == Format::Protobuf && isatty(STDOUT_FILENO))
        throw std::invalid_argument("redirect binary output to a file or pipe (SSH without PTY)");

    handleSignals();
    Output output;
    Sampler sampler(interval_ms);
    const uint64_t period = interval_ms * 1000000ULL;
    uint64_t next = monotonicNs(), skipped = 0;
    for (uint64_t i = 0; !stopping && (!count || i < count); ++i) {
        if (!waitUntil(next)) break;
        if (!output.send(encode(sampler.sample(skipped), format))) break;
        next += period;
        const uint64_t now = monotonicNs();
        if (now > next) {
            const uint64_t missed = 1 + (now - next) / period;
            skipped += missed;
            next += missed * period;
        }
    }
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    try {
        return run(argc, argv);
    } catch (const std::invalid_argument& e) {
        std::fprintf(stderr, "embwave-collector: %s\n%s", e.what(), help);
        return 2;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "embwave-collector: %s\n", e.what());
        return 1;
    }
}
