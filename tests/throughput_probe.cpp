// Opt-in Linux workload. Sender and receiver share a monotonic clock.
// No device, external destination, collector or elevated privileges required.
#include <arpa/inet.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <exception>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>
#ifdef EMBWAVE_TCP_POINTS
#include <future>
#include <pthread.h>
#endif

namespace {
using Ns = std::int64_t;
constexpr Ns second = 1'000'000'000;
constexpr Ns period = 1'000'000;
constexpr int fps = second / period;

int checked(int result, const char *what) {
    if (result < 0) throw std::system_error(errno, std::generic_category(), what);
    return result;
}

Ns now(clockid_t clock = CLOCK_MONOTONIC) {
    timespec t{};
    checked(clock_gettime(clock, &t), "clock_gettime");
    return t.tv_sec * second + t.tv_nsec;
}

void sleepUntil(Ns ns) {
    const timespec t{ns / second, ns % second};
    int error;
    do error = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, nullptr);
    while (error == EINTR);
    if (error) throw std::system_error(error, std::generic_category(), "clock_nanosleep");
}

struct Socket {
    const int fd;
    explicit Socket(int value = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0))
        : fd(checked(value, "socket")) {}
    ~Socket() { close(fd); }
    Socket(const Socket &) = delete;
};

// Bind only to loopback on an OS-assigned port. Close the listener as soon
// as we have verified that the peer is this process's own sender.
int connectPair(int tx) {
    Socket listener;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t size = sizeof(addr);
    auto *address = reinterpret_cast<sockaddr *>(&addr);
    checked(bind(listener.fd, address, size), "bind");
    checked(getsockname(listener.fd, address, &size), "listen address");
    checked(listen(listener.fd, 1), "listen");
    const int yes = 1;
    checked(setsockopt(tx, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof(yes)), "TCP_NODELAY");
    checked(connect(tx, address, size), "connect");
    checked(getsockname(tx, address, &size), "sender address");
    const auto senderPort = addr.sin_port;
    const int rx = checked(accept4(listener.fd, address, &size, SOCK_CLOEXEC), "accept");
    if (senderPort != addr.sin_port || addr.sin_addr.s_addr != htonl(INADDR_LOOPBACK)) {
        close(rx);
        throw std::runtime_error("unexpected local peer");
    }
    return rx;
}

struct Config {
    int rate = 0, seconds = 8, warmup = 2;
    bool perSecond = false;
};

Config options(int argc, char **argv) {
    Config c;
    for (int i = 1; i < argc; ++i) {
        const std::string_view flag = argv[i];
        if (flag == "--per-second") {
            c.perSecond = true;
            continue;
        }
        if (++i == argc) throw std::invalid_argument("missing value");
        const std::string_view value = argv[i];
        int number = 0;
        const auto end = value.data() + value.size();
        const auto parsed = std::from_chars(value.data(), end, number);
        if (parsed.ec != std::errc{} || parsed.ptr != end) throw std::invalid_argument("expected an integer");
        if (flag == "--mbps") c.rate = number;
        else if (flag == "--seconds") c.seconds = number;
        else if (flag == "--warmup") c.warmup = number;
        else throw std::invalid_argument("unknown option");
    }
    if ((c.rate != 375 && c.rate != 200) || c.seconds < 1 || c.seconds > 600 ||
        c.warmup < 0 || c.warmup > 60)
        throw std::invalid_argument("usage: --mbps 375|200 [--seconds 1..600] [--warmup 0..60] [--per-second]");
    return c;
}

// Stream records contain an eight-byte sequence, a fixed payload and an
// eight-byte end marker. Only the payload contributes to goodput.
using Record = std::vector<unsigned char>;
using Seq = std::uint64_t;
#ifdef EMBWAVE_TCP_POINTS
// In this separate test build, even the unobserved baseline executes the
// same four stores. Resolve their source lines and read the live argument.
__attribute__((noinline, no_icf)) void txBegin(Seq frame_id) {
    volatile Seq submitted = frame_id;
    (void)submitted;
}
__attribute__((noinline, no_icf)) void txEnd(Seq frame_id) {
    volatile Seq sent = frame_id;
    (void)sent;
}
__attribute__((noinline, no_icf)) void rxBegin(Seq frame_id) {
    volatile Seq received = frame_id;
    (void)received;
}
__attribute__((noinline, no_icf)) void rxEnd(Seq frame_id) {
    volatile Seq checkedFrame = frame_id;
    (void)checkedFrame;
}

void checkpoint(const char *message) {
    std::cout << message << std::endl;
    std::string command;
    if (!std::getline(std::cin, command) || command != "continue")
        throw std::runtime_error("benchmark interrupted");
}
#endif

void sendFrame(int fd, Record &data, Seq seq) {
    std::memcpy(data.data(), &seq, sizeof(seq));
    const Seq marker = ~seq;
    std::memcpy(data.data() + data.size() - sizeof(marker), &marker, sizeof(marker));
    for (std::size_t pos = 0; pos < data.size();) {
        const auto n = send(fd, data.data() + pos, data.size() - pos, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) throw std::runtime_error("send failed or timed out");
        pos += n;
    }
}

void receive(int fd, Record &data, std::vector<Ns> &arrivals, Seq warmup) {
    Seq next = 0;
    for (;;) {
        for (std::size_t pos = 0; pos < data.size();) {
            const auto n = recv(fd, data.data() + pos, data.size() - pos, MSG_WAITALL);
            if (n < 0 && errno == EINTR) continue;
            if (n == 0 && pos == 0) return;
            if (n <= 0) throw std::runtime_error("truncated frame or receive timeout");
            pos += n;
        }
#ifndef EMBWAVE_TCP_POINTS
        const Ns arrival = now();
#endif
        Seq seq, marker;
        std::memcpy(&seq, data.data(), sizeof(seq));
#ifdef EMBWAVE_TCP_POINTS
        if (seq >= warmup) rxBegin(seq);
#endif
        std::memcpy(&marker, data.data() + data.size() - sizeof(marker), sizeof(marker));
        if (seq < next || seq >= warmup + arrivals.size() || marker != ~seq)
            throw std::runtime_error("invalid frame sequence or marker");
#ifdef EMBWAVE_TCP_POINTS
        if (seq >= warmup) rxEnd(seq);
        const Ns arrival = now();
#endif
        if (seq >= warmup) arrivals[seq - warmup] = arrival;
        next = seq + 1;
    }
}

struct Run {
    std::vector<Ns> releases, arrivals;
    Ns start = 0, cpu = 0;
    long peakKiB = 0;
};

Run measure(const Config &c) {
    Socket tx, rx(connectPair(tx.fd));
    const timeval timeout{5, 0};
    checked(setsockopt(tx.fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)), "send timeout");
    checked(setsockopt(rx.fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)), "receive timeout");
    const int warmup = c.warmup * fps;
    const int count = c.seconds * fps;
    Run run;
    run.releases.resize(count);
    run.arrivals.resize(count);
    Record payload(c.rate * 1000 + 2 * sizeof(Seq), 0x5a), input(payload.size());
    std::exception_ptr failure;
#ifdef EMBWAVE_TCP_POINTS
    std::promise<void> ready, start, drained, release;
#endif
    std::thread reader([&] {
#ifdef EMBWAVE_TCP_POINTS
        pthread_setname_np(pthread_self(), "ew-tcp-rx");
        ready.set_value();
        start.get_future().wait();
#endif
        try {
            receive(rx.fd, input, run.arrivals, warmup);
        } catch (...) {
            failure = std::current_exception();
            shutdown(rx.fd, SHUT_RDWR);
        }
#ifdef EMBWAVE_TCP_POINTS
        drained.set_value();
        release.get_future().wait();
#endif
    });
    try {
#ifdef EMBWAVE_TCP_POINTS
        ready.get_future().wait();
        checkpoint("ready");
        start.set_value();
#endif
        run.start = now() + 50 * period + warmup * period;
        for (int i = -warmup; i < count; ++i) {
            const Ns due = run.start + i * period;
            if (now() < due) sleepUntil(due);
            if (i == 0) run.cpu = now(CLOCK_PROCESS_CPUTIME_ID);
            const Ns released = now();
            if (i >= 0) run.releases[i] = released;
            // A producer with one slot has already overwritten this frame.
            // Do not create an artificial catch-up burst after a stall.
            if (released < due + period) {
#ifdef EMBWAVE_TCP_POINTS
                if (i >= 0) txBegin(i + warmup);
#endif
                sendFrame(tx.fd, payload, i + warmup);
#ifdef EMBWAVE_TCP_POINTS
                if (i >= 0) txEnd(i + warmup);
#endif
            }
        }
        checked(shutdown(tx.fd, SHUT_WR), "shutdown");
        sleepUntil(run.start + c.seconds * second);
#ifdef EMBWAVE_TCP_POINTS
        drained.get_future().wait();
        run.cpu = now(CLOCK_PROCESS_CPUTIME_ID) - run.cpu;
        // Keep both TIDs alive until the driver has disabled and drained perf.
        checkpoint("done");
        release.set_value();
#endif
    } catch (...) {
        shutdown(tx.fd, SHUT_RDWR);
#ifdef EMBWAVE_TCP_POINTS
        try {start.set_value();} catch (const std::future_error &) {}
        release.set_value();
#endif
        reader.join();
        throw;
    }
    reader.join();
    if (failure) std::rethrow_exception(failure);
#ifndef EMBWAVE_TCP_POINTS
    run.cpu = now(CLOCK_PROCESS_CPUTIME_ID) - run.cpu;
#endif
    // ru_maxrss can include the launcher's footprint between fork and exec.
    // VmHWM is specific to the current address space, before report buffers.
    std::ifstream status("/proc/self/status");
    std::string line;
    while (std::getline(status, line))
        if (std::sscanf(line.c_str(), "VmHWM: %ld kB", &run.peakKiB) == 1) break;
    return run;
}

void distribution(const char *name, std::vector<Ns> &samples) {
    const auto key = [&](const char *suffix) { std::cout << ",\"" << name << suffix << "\":"; };
    key("_p99_us");
    if (samples.empty()) std::cout << "null";
    else {
        // One-based nearest rank, ceil(0.99 * n).
        auto rank = samples.begin() + (samples.size() * 99 - 1) / 100;
        std::nth_element(samples.begin(), rank, samples.end());
        std::cout << *rank / 1e3;
    }
    key("_max_us");
    if (samples.empty()) std::cout << "null";
    else std::cout << *std::max_element(samples.begin(), samples.end()) / 1e3;
}

// Aggregate outside the measurement interval. Group per-second samples by
// scheduled release; include a slow final drain in the overall denominator.
void report(const Config &c, const Run &run, int offset, int seconds, bool overall) {
    const int count = seconds * fps;
    const int first = offset * fps;
    Ns elapsed = seconds * second;
    int skipped = 0, late = 0;
    std::vector<Ns> release, latency, transfer;
    for (int i = first; i < first + count; ++i) {
        const Ns due = run.start + i * period;
        const Ns delay = run.releases[i] - due;
        release.push_back(delay);
        if (delay >= period) ++skipped;
        if (!run.arrivals[i]) continue;
        const Ns endToEnd = run.arrivals[i] - due;
        latency.push_back(endToEnd);
        transfer.push_back(run.arrivals[i] - run.releases[i]);
        if (endToEnd >= period) ++late;
        if (overall) elapsed = std::max(elapsed, run.arrivals[i] - run.start);
    }
    const int received = static_cast<int>(latency.size());
    const double rates = c.rate * 1000. / 1e6 * second / elapsed;
    std::cout << "{\"target_MBps\":" << c.rate << ",\"elapsed_s\":" << elapsed / 1e9
              << ",\"received_MBps\":" << rates * received << ",\"on_time_MBps\":" << rates * (received - late)
              << ",\"expected_frames\":" << count << ",\"sent_frames\":" << count - skipped
              << ",\"received_frames\":" << received << ",\"missing_frames\":" << count - received
              << ",\"skipped_frames\":" << skipped << ",\"transport_missing_frames\":" << count - skipped - received
              << ",\"late_frames\":" << late;
    distribution("release", release);
    distribution("latency", latency);
    distribution("transfer", transfer);
    if (overall) {
        std::cout << ",\"warmup_s\":" << c.warmup << ",\"configured_s\":" << c.seconds
                  << ",\"frame_payload_bytes\":" << c.rate * 1000 << ",\"period_us\":" << period / 1000
                  << ",\"start_mono_ns\":" << run.start << ",\"cpu_pct\":" << 100. * run.cpu / elapsed
                  << ",\"rss_peak_kib\":";
        if (run.peakKiB > 0) std::cout << run.peakKiB;
        else std::cout << "null";
        if (c.perSecond) {
            std::cout << ",\"per_second\":[";
            for (int i = 0; i < c.seconds; ++i) {
                if (i) std::cout << ',';
                report(c, run, i, 1, false);
            }
            std::cout << ']';
        }
    } else std::cout << ",\"offset_s\":" << offset;
    std::cout << '}';
}
} // namespace

int main(int argc, char **argv) {
    try {
        const auto config = options(argc, argv);
        const auto result = measure(config);
        std::cout << std::fixed << std::setprecision(6);
        report(config, result, 0, config.seconds, true);
        std::cout << '\n';
        return 0;
    } catch (const std::exception &error) {
        std::cerr << "throughput_probe: " << error.what() << '\n';
        return 1;
    }
}
