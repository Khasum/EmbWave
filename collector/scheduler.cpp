#include "scheduler.h"

#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace embwave {
namespace {

constexpr size_t max_line = 16 * 1024;
constexpr size_t max_events = 4096;

std::string valueAfter(std::string_view line, std::string_view key) {
    const auto pos = line.find(key);
    if (pos == line.npos) return {};
    const auto begin = pos + key.size();
    const auto end = line.find_first_of(" \t\r\n", begin);
    return std::string(line.substr(begin, end == line.npos ? line.size() - begin : end - begin));
}

bool unsignedValue(std::string_view text, uint32_t &value) {
    if (text.empty()) return false;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size();
}

bool traceTimestamp(std::string_view text, uint64_t &value) {
    // ftrace timestamps are seconds with up to nanosecond precision. Parse
    // decimal digits directly so large boot times do not lose nanoseconds in
    // a double conversion.
    const auto dot = text.find('.');
    const auto whole = dot == text.npos ? text : text.substr(0, dot);
    uint64_t seconds = 0;
    if (whole.empty() || std::from_chars(whole.data(), whole.data() + whole.size(), seconds).ec != std::errc{})
        return false;
    uint64_t nanos = 0;
    if (dot != text.npos) {
        auto fraction = text.substr(dot + 1);
        if (fraction.empty()) return false;
        size_t digits = 0;
        for (const auto c : fraction) {
            if (c < '0' || c > '9' || digits == 9) return false;
            nanos = nanos * 10 + uint64_t(c - '0');
            ++digits;
        }
        while (digits++ < 9) nanos *= 10;
    }
    if (seconds > UINT64_MAX / 1000000000ULL) return false;
    value = seconds * 1000000000ULL + nanos;
    return true;
}

bool readCounter(std::string_view line, std::string_view key, uint64_t &value) {
    const auto pos = line.find(key);
    if (pos == line.npos) return false;
    const auto begin = pos + key.size();
    const auto end = line.find_first_of(" \t\r\n", begin);
    const auto text = line.substr(begin, end == line.npos ? line.size() - begin : end - begin);
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size();
}

std::string findTraceRoot() {
    for (const char *root : {"/sys/kernel/tracing", "/sys/kernel/debug/tracing"}) {
        const std::string path = std::string(root) + "/events/sched/sched_switch/enable";
        if (::access(path.c_str(), F_OK) == 0) return root;
    }
    return {};
}

} // namespace

bool parseTraceSwitchLine(std::string_view line, SchedulerSwitch &out) {
    const auto marker = line.find("sched_switch:");
    if (marker == line.npos) return false;
    const auto cpuBegin = line.find('[', 0);
    const auto cpuEnd = cpuBegin == line.npos ? line.npos : line.find(']', cpuBegin + 1);
    if (cpuBegin == line.npos || cpuEnd == line.npos) return false;
    int cpu = -1;
    const auto cpuText = line.substr(cpuBegin + 1, cpuEnd - cpuBegin - 1);
    const auto cpuResult = std::from_chars(cpuText.data(), cpuText.data() + cpuText.size(), cpu);
    if (cpuResult.ec != std::errc{} || cpuResult.ptr != cpuText.data() + cpuText.size() || cpu < 0)
        return false;
    const auto timestampColon = line.rfind(':', marker);
    if (timestampColon == line.npos) return false;
    const auto timestampStart = line.find_last_of(" \t", timestampColon);
    if (timestampStart == line.npos || timestampStart + 1 >= timestampColon) return false;
    const auto timestampText = line.substr(timestampStart + 1,
                                           timestampColon - timestampStart - 1);
    uint64_t timestamp = 0;
    if (!traceTimestamp(timestampText, timestamp)) return false;
    if (!unsignedValue(valueAfter(line, "prev_pid="), out.prev_pid) ||
        !unsignedValue(valueAfter(line, "next_pid="), out.next_pid))
        return false;
    out.timestamp_ns = timestamp;
    out.cpu = cpu;
    out.prev_comm = valueAfter(line, "prev_comm=");
    out.next_comm = valueAfter(line, "next_comm=");
    out.prev_state = valueAfter(line, "prev_state=");
    return true;
}

SchedulerSampler::SchedulerSampler(SchedulerMode mode) {
    setup(mode);
}

SchedulerSampler::~SchedulerSampler() {
    close();
}

void SchedulerSampler::setup(SchedulerMode mode) {
    capability_.backend = mode == SchedulerMode::Perf ? "perf" : mode == SchedulerMode::Tracefs ? "tracefs" : mode == SchedulerMode::Auto ? "auto" : "off";
    if (mode == SchedulerMode::Off) {
        capability_.status = "CPU 调度事件采集未启用";
        return;
    }
    if (mode == SchedulerMode::Perf) {
        capability_.status = "perf 调度后端尚未启用，当前仅支持 tracefs";
        return;
    }
    trace_root_ = findTraceRoot();
    if (trace_root_.empty()) {
        capability_.status = "tracefs 未挂载或 sched_switch 事件不可用";
        return;
    }
    enable_path_ = trace_root_ + "/events/sched/sched_switch/enable";
    pipe_path_ = trace_root_ + "/trace_pipe";
    int enable = ::open(enable_path_.c_str(), O_RDONLY | O_CLOEXEC);
    char state = 0;
    const auto n = enable < 0 ? -1 : ::read(enable, &state, 1);
    if (enable >= 0) ::close(enable);
    const bool already = n == 1 && state == '1';
    if (!already) {
        enable = ::open(enable_path_.c_str(), O_WRONLY | O_CLOEXEC);
        if (enable < 0 || ::write(enable, "1", 1) != 1) {
            if (enable >= 0) ::close(enable);
            capability_.permission_denied = errno == EACCES || errno == EPERM;
            capability_.status = capability_.permission_denied ? "tracefs sched_switch 权限不足" : "无法启用 tracefs sched_switch";
            return;
        }
        ::close(enable);
        enabled_by_us_ = true;
    }
    pipe_fd_ = ::open(pipe_path_.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (pipe_fd_ < 0) {
        capability_.permission_denied = errno == EACCES || errno == EPERM;
        capability_.status = capability_.permission_denied ? "tracefs trace_pipe 权限不足" : "无法打开 tracefs trace_pipe";
        if (enabled_by_us_) {
            int disable = ::open(enable_path_.c_str(), O_WRONLY | O_CLOEXEC);
            if (disable >= 0) { const auto ignored = ::write(disable, "0", 1); (void)ignored; ::close(disable); }
            enabled_by_us_ = false;
        }
        return;
    }
    capability_.supported = true;
    capability_.status = "tracefs sched_switch 调度事件采集中";
    active_.resize(256);
}

void SchedulerSampler::close() {
    if (pipe_fd_ >= 0) ::close(pipe_fd_);
    pipe_fd_ = -1;
    if (enabled_by_us_ && !enable_path_.empty()) {
        const int disable = ::open(enable_path_.c_str(), O_WRONLY | O_CLOEXEC);
        if (disable >= 0) { const auto ignored = ::write(disable, "0", 1); (void)ignored; ::close(disable); }
    }
    enabled_by_us_ = false;
}

void SchedulerSampler::updateOverrun(SchedulerData &out) {
    if (trace_root_.empty()) return;
    uint64_t total = 0;
    const std::filesystem::path root = std::filesystem::path(trace_root_) / "per_cpu";
    std::error_code error;
    for (const auto &entry : std::filesystem::directory_iterator(root, error)) {
        if (error || !entry.is_directory()) continue;
        std::ifstream stats(entry.path() / "stats");
        std::string line;
        while (std::getline(stats, line)) {
            uint64_t value = 0;
            if (readCounter(line, "overrun:", value)) total += value;
        }
    }
    if (!have_overrun_) {
        last_overrun_ = total;
        have_overrun_ = true;
    } else if (total >= last_overrun_) {
        out.lost_events += total - last_overrun_;
        last_overrun_ = total;
    } else {
        last_overrun_ = total;
    }
}

void SchedulerSampler::drain(SchedulerData &out) {
    char bytes[64 * 1024];
    for (;;) {
        const auto n = ::read(pipe_fd_, bytes, sizeof bytes);
        if (n > 0) {
            pending_.append(bytes, static_cast<size_t>(n));
            if (pending_.size() > max_line * 2) {
                const auto cut = pending_.find('\n');
                if (cut == pending_.npos || cut > max_line) {
                    ++out.lost_events;
                    pending_.clear();
                }
            }
            size_t begin = 0;
            for (;;) {
                const auto end = pending_.find('\n', begin);
                if (end == pending_.npos) {
                    pending_.erase(0, begin);
                    break;
                }
                const auto line = std::string_view(pending_).substr(begin, end - begin);
                begin = end + 1;
                if (line.size() > max_line) { ++out.lost_events; continue; }
                if (line.find("sched_switch:") == line.npos) continue;
                SchedulerSwitch change;
                if (!parseTraceSwitchLine(line, change)) {
                    ++out.parse_errors;
                    continue;
                }
                ++out.events_seen;
                if (change.cpu < 0 || static_cast<size_t>(change.cpu) >= active_.size())
                    active_.resize(static_cast<size_t>(std::max(change.cpu + 1, 1)));
                auto &active = active_[static_cast<size_t>(change.cpu)];
                if (active.tid && change.timestamp_ns >= active.start_ns && out.events.size() < max_events) {
                    out.events.push_back({active.start_ns, change.timestamp_ns, active.tid, active.tid,
                                          static_cast<uint32_t>(change.cpu), active.comm, "running",
                                          "tracefs:sched_switch"});
                } else if (active.tid && change.timestamp_ns < active.start_ns) {
                    ++out.parse_errors;
                }
                active.start_ns = change.timestamp_ns;
                active.tid = change.next_pid;
                active.comm = std::move(change.next_comm);
            }
        } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
            break;
        } else {
            if (n < 0) ++out.lost_events;
            break;
        }
    }
    if (out.events.size() >= max_events) ++out.lost_events;
}

SchedulerData SchedulerSampler::sample() {
    SchedulerData out = capability_;
    out.events.clear();
    out.lost_events = 0;
    out.parse_errors = 0;
    out.events_seen = 0;
    if (!capability_.supported || pipe_fd_ < 0) return out;
    drain(out);
    updateOverrun(out);
    lost_total_ += out.lost_events;
    parse_total_ += out.parse_errors;
    events_total_ += out.events_seen;
    out.lost_events = lost_total_;
    out.parse_errors = parse_total_;
    out.events_seen = events_total_;
    return out;
}

} // namespace embwave
