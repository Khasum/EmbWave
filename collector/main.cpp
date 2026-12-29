#include "sampler.h"
#include "point.h"
#include "watch.h"
#include "watch_launch.h"
#include "watch_symbols.h"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstdio>
#include <stdexcept>
#include <string_view>
#include <system_error>

namespace {

using namespace embwave;
volatile sig_atomic_t stopping = 0;

void stop(int signal) { stopping = signal; }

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
    "                         [--managed] [--system-only] [--scheduler off|auto|tracefs|perf]\n"
    "       embwave-collector --watch PID START_TICKS BOOT_ID\n"
    "       embwave-collector --watch-info PID START_TICKS BOOT_ID\n"
    "       embwave-collector --point PID START_TICKS BOOT_ID\n"
    "  Point: LIST, LOCALS BUILD_ID FILE_OFFSET, DISARM [TAG], PING, STOP.\n"
    "         CONDITION TAG FIELD COMPARATOR THRESHOLD PRE_NS POST_NS COOLDOWN_NS REPEAT [CAPACITY]\n"
    "         CONDITION-OFF TAG\n"
    "         CONDITION-SPOOL LIST [AFTER LIMIT MAX_BYTES], GET [AFTER LIMIT MAX_BYTES], CLEAR\n"
    "         ARM BUILD_ID TID THREAD_TICKS FILE_OFFSET EVERY_N [ID,ID,...]\n"
    "         SLOTS BUILD_ID TID THREAD_TICKS FILE_OFFSET\n"
    "         GROUP BUILD_ID TAG:TID:THREAD_TICKS:FILE_OFFSET:EVERY_N:IDS [...]\n"
    "         TAG: A-P. IDS: comma-separated local IDs or - for metadata only.\n"
    "       embwave-collector --watch-run PROGRAM [ARG ...]\n"
    "  --watch-run: local opt-in, let same-UID Watch clients observe this child only.\n"
    "  Watch: managed read-only stream. SET REV MS [ID ...] yields JSON.\n"
    "  FAST REV US COUNT CPU [ID ...] yields EWF1 batches. 0 COUNT: continuous.\n"
    "  CPU -1: inherit affinity. US 100..1000000. No IDs: stop sampling.\n"
    "  Default: one JSON line. --count 0 runs until stopped or output closes.\n"
    "  Interval: 500..5000 ms (default 1000). The first sample establishes baselines.\n"
    "  --managed: exit on stdin EOF, STOP, or 15 s without a PING line.\n"
    "  --system-only: skip process enumeration and paths, retain collector statistics.\n"
    "  --scheduler: optional CPU sched_switch events. Default off; auto/tracefs use tracefs.\n"
    "  PATHS [PID:START_TICKS ...] replaces the managed path list (up to 16 entries).\n"
    "  Protobuf: uint32 big-endian length + embwave.v1.Snapshot, max 16 MiB.\n";

uint32_t number(std::string_view arg) {
    uint32_t value = 0;
    const auto end = arg.data() + arg.size();
    const auto result = std::from_chars(arg.data(), end, value);
    if (result.ec != std::errc{} || result.ptr != end)
        throw std::invalid_argument("expected an unsigned integer");
    return value;
}

// An entire PATHS line replaces the subscription atomically. Only numeric
// process identity pairs are accepted; clients cannot specify file names.
constexpr size_t maxTargets = 16;
constexpr size_t maxCommand = 5 + maxTargets * (1 + 10 + 1 + 20); // PATHS + 16 pairs
PathTargets parsePaths(std::string_view args) {
    PathTargets paths;
    const auto end = args.data() + args.size();
    auto pos = args.data();
    for (size_t count = 0; pos < end; ++count) {
        if (count >= maxTargets || *pos != ' ') throw std::runtime_error("invalid PATHS list");
        int pid = 0;
        const auto id = std::from_chars(pos + 1, end, pid);
        if (id.ec != std::errc{} || pid <= 0 || id.ptr == end || *id.ptr != ':')
            throw std::runtime_error("invalid PATHS PID");
        uint64_t ticks = 0;
        const auto start = std::from_chars(id.ptr + 1, end, ticks);
        if (start.ec != std::errc{}) throw std::runtime_error("invalid PATHS start ticks");
        paths.emplace(pid, ticks);
        pos = start.ptr;
    }
    return paths;
}

// Check control input while both sleeping and waiting for a blocked reader.
// Only complete PING lines extend the lease. Unmanaged pipelines ignore stdin.
class Control {
    static constexpr uint64_t lease = 15000000000ULL;
    uint64_t expires_ = 0;
    int input_,output_;
    std::string line_;
    watch::Reader *watch_ = nullptr;
    PathTargets paths_;
    bool readCommands() {
        char bytes[128];
        const auto n = read(input_, bytes, sizeof bytes);
        if (n <= 0) return n < 0 && errno == EINTR;
        for (ssize_t i = 0; i < n; ++i) {
            if (bytes[i] == '\n') {
                if (line_ == "STOP") return false;
                if (line_ == "PING") expires_ = monotonicNs() + lease;
                else if (watch_) {
                    const bool fast = line_.compare(0,5,"FAST ")==0;
                    if (!fast && line_.compare(0,4,"SET ")!=0)
                        throw watch::Error("command","变量观察只接受 SET、FAST、PING 和 STOP");
                    watch_->select(std::string_view(line_).substr(fast ? 5 : 4),fast);
                } else if (line_.compare(0, 5, "PATHS") == 0)
                    paths_ = parsePaths(std::string_view(line_).substr(5));
                else throw std::runtime_error("invalid control command");
                line_.clear();
            } else {
                if (line_.size() >= maxCommand) {
                    if (watch_) throw watch::Error("command","订阅指令过长");
                    throw std::runtime_error("control command too long");
                }
                line_ += bytes[i];
            }
        }
        return true;
    }
public:
    explicit Control(bool managed,int fd=-1) : expires_(managed ? monotonicNs() + lease : 0),
        input_(fd<0 ? STDIN_FILENO : fd),output_(fd<0 ? STDOUT_FILENO : fd) {}
    void watchReader(watch::Reader *reader) { watch_ = reader; }
    const PathTargets& paths() const { return paths_; }
    bool waitUntil(uint64_t deadline, bool writable = false) {
        const auto initial = watch_ ? watch_->revision() : 0;
        while (!stopping) {
            const auto now = monotonicNs();
            if (expires_ && now >= expires_) throw std::runtime_error("heartbeat timeout");
            if (now >= deadline) return true;
            pollfd fds[]{{output_, short(writable ? POLLOUT : 0), 0},
                         {expires_ ? input_ : -1, POLLIN, 0},
                         {watch_ && !writable ? watch_->readyFd() : -1, POLLIN, 0}};
            const auto end = expires_ ? std::min(deadline, expires_) : deadline;
            const int ready = poll(fds, 3, static_cast<int>((end - now + 999999) / 1000000));
            if (ready < 0 && errno != EINTR) throw std::runtime_error("channel poll failed");
            if (ready <= 0) continue;
            if (fds[0].revents & (POLLHUP | POLLERR | POLLNVAL)) return false;
            if (fds[1].revents & (POLLHUP | POLLERR | POLLNVAL)) return false;
            if ((fds[1].revents & POLLIN) && !readCommands()) return false;
            if (!writable && watch_ && watch_->revision()!=initial) return true;
            if (fds[2].revents & POLLIN) return true;
            if (fds[0].revents & POLLOUT) return true;
        }
        return false;
    }
};

class Output {
    int fd_, flags_;
public:
    explicit Output(int fd=-1) : fd_(fd<0 ? STDOUT_FILENO : fd), flags_(fcntl(fd_,F_GETFL)) {
        if (flags_ < 0 || fcntl(fd_, F_SETFL, flags_ | O_NONBLOCK) < 0)
            throw std::runtime_error("cannot initialize stdout");
    }
    ~Output() { fcntl(fd_, F_SETFL, flags_); }
    bool send(std::string_view frame, Control& control) const {
        const auto deadline = monotonicNs() + 15000000000ULL;
        while (!frame.empty() && !stopping) {
            // A trickling reader can repeatedly wake poll and make partial
            // progress. The time budget is for the whole frame.
            if (monotonicNs() >= deadline) throw std::runtime_error("output timeout after 15s");
            const auto n = write(fd_, frame.data(), frame.size());
            if (n > 0) {
                frame.remove_prefix(static_cast<size_t>(n));
                continue;
            }
            if (n < 0 && errno == EPIPE) return false;
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                if (!control.waitUntil(deadline, true)) return false;
                continue;
            }
            throw std::runtime_error("write to stdout failed");
        }
        return !stopping;
    }
};

int serveWatch(int pid,std::string_view ticks,std::string_view boot,int channel) {
    Output out(channel);
    Control control(true,channel);
    try {
        watch::Reader reader(pid,ticks,boot);
        control.watchReader(&reader);
        if (!out.send(reader.catalogFrame(),control)) return 0;
        uint64_t next=monotonicNs();
        while (control.waitUntil(next)) {
            const auto rev=reader.revision();
            if (!out.send(reader.sample(),control)) break;
            const auto now=monotonicNs();
            const auto period=reader.periodNs();
            if (rev!=reader.revision()) next=now;
            else if (next>now) next=now+period;
            else next+=((now-next)/period+1)*period;
        }
        return 0;
    } catch (const watch::Error &e) {
        control.watchReader(nullptr);
        out.send(watch::failure(e),control);
        return 1;
    }
}

int run(int argc, char** argv) {
    if (argc==5 && std::string_view(argv[1])=="--point") {
        if (isatty(STDOUT_FILENO)) throw std::invalid_argument("point requires a pipe");
        const auto pid=number(argv[2]);
        if (!pid || pid>INT32_MAX) throw std::invalid_argument("invalid PID");
        handleSignals();
        return point::serve(int(pid),argv[3],argv[4],stopping);
    }
    if (argc>=3 && std::string_view(argv[1])=="--watch-run")
        return watch::launch(argv+2,serveWatch,stopping,handleSignals);
    if (argc==5 && (std::string_view(argv[1])=="--watch" || std::string_view(argv[1])=="--watch-info")) {
        if (isatty(STDOUT_FILENO)) throw std::invalid_argument("watch requires a pipe");
        const auto pid=number(argv[2]);
        if (!pid || pid>INT32_MAX) throw std::invalid_argument("invalid PID");
        handleSignals();
        if (std::string_view(argv[1])=="--watch-info") {
            Control control(false);
            Output out;
            try {
                return out.send(watch::frame(watch::inspectTarget(int(pid),argv[3],argv[4])),control) ? 0 : 1;
            } catch (const watch::Error &e) {
                out.send(watch::failure(e),control);
                return 1;
            }
        }
        const int result=watch::relay(int(pid),argv[3],argv[4],stopping);
        return result<0 ? serveWatch(int(pid),argv[3],argv[4],-1) : result;
    }
    uint32_t interval_ms = 1000, count = 1;
    Format format = Format::JsonLines;
    bool managed = false, system_only = false;
    SchedulerMode scheduler_mode = SchedulerMode::Off;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--managed") { managed = true; continue; }
        if (arg == "--system-only") { system_only = true; continue; }
        if (arg == "--help" || arg == "-h") { std::fputs(help, stdout); return 0; }
        if (arg == "--version") { std::puts("embwave-collector " EMBWAVE_VERSION); return 0; }
        if (++i >= argc) throw std::invalid_argument("unknown option or missing value");
        const std::string_view value = argv[i];
        if (arg == "--count") count = number(value);
        else if (arg == "--interval-ms") interval_ms = number(value);
        else if (arg == "--scheduler" && value == "off") scheduler_mode = SchedulerMode::Off;
        else if (arg == "--scheduler" && value == "auto") scheduler_mode = SchedulerMode::Auto;
        else if (arg == "--scheduler" && value == "tracefs") scheduler_mode = SchedulerMode::Tracefs;
        else if (arg == "--scheduler" && value == "perf") scheduler_mode = SchedulerMode::Perf;
        else if (arg == "--format" && value == "protobuf") format = Format::Protobuf;
        else if (arg == "--format" && value == "jsonl") format = Format::JsonLines;
        else throw std::invalid_argument("unknown option or format");
    }
    if (interval_ms < 500 || interval_ms > 5000)
        throw std::invalid_argument("interval must be 500..5000 ms");
    if (format == Format::Protobuf && isatty(STDOUT_FILENO))
        throw std::invalid_argument("redirect binary output to a file or pipe (SSH without PTY)");

    handleSignals();
    Control control(managed);
    Output output;
    Sampler sampler(interval_ms, managed, system_only, scheduler_mode);
    const uint64_t period = interval_ms * 1000000ULL;
    uint64_t next = monotonicNs(), skipped = 0;
    for (uint64_t i = 0; !stopping && (!count || i < count); ++i) {
        if (!control.waitUntil(next)) break;
        if (!output.send(encode(sampler.sample(skipped, control.paths()), format), control)) break;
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
