#include "sampler.h"

#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

#include <fstream>
#include <stdexcept>
#include <string_view>

namespace embwave {

uint64_t monotonicNs() {
    timespec now{};
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
        throw std::runtime_error("CLOCK_MONOTONIC unavailable");
    return uint64_t(now.tv_sec) * 1000000000ULL + now.tv_nsec;
}

namespace {

// Diagnostic only. A kernel or container without this clock must still
// provide the usual snapshot, with no raw timestamp and no invented zero.
std::optional<uint64_t> rawMonotonicNs() {
#ifdef CLOCK_MONOTONIC_RAW
    timespec raw{};
    if (clock_gettime(CLOCK_MONOTONIC_RAW, &raw) == 0)
        return uint64_t(raw.tv_sec) * 1000000000ULL + raw.tv_nsec;
#endif
    return std::nullopt;
}

std::string lineFrom(const char* path, std::string_view key = {}) {
    std::ifstream file(path);
    std::string line;
    while (std::getline(file, line)) {
        if (line.compare(0, key.size(), key) != 0) continue;
        if (const auto nul = line.find('\0'); nul != line.npos) line.resize(nul);
        const auto value = line.find_first_not_of(" \t:=\"", key.size());
        if (value != line.npos)
            return line.substr(value, line.find_last_not_of(" \t\r\"") + 1 - value);
    }
    return {};
}

Host probeHost() {
    Host host;
    utsname identity{};
    if (uname(&identity) != 0) throw std::runtime_error("uname failed");
    host.arch = identity.machine;
    host.hostname = identity.nodename;
    host.kernel = identity.release;
    host.clock_ticks = sysconf(_SC_CLK_TCK);
    host.page_size = sysconf(_SC_PAGESIZE);
    if (host.clock_ticks <= 0 || host.page_size <= 0)
        throw std::runtime_error("invalid system tick or page size");
    host.boot_id = lineFrom("/proc/sys/kernel/random/boot_id");
    host.os = lineFrom("/etc/os-release", "PRETTY_NAME=");
    if (host.os.empty()) host.os = lineFrom("/usr/lib/os-release", "PRETTY_NAME=");
    host.board = lineFrom("/proc/device-tree/model");
    host.cpu_model = lineFrom("/proc/cpuinfo", "model name");
    if (host.cpu_model.empty()) {
        const auto part = lineFrom("/proc/cpuinfo", "CPU part");
        const auto vendor = lineFrom("/proc/cpuinfo", "CPU implementer");
        if (!part.empty() && !vendor.empty())
            host.cpu_model = "implementer " + vendor + ", part " + part;
    }
    return host;
}

} // namespace

Sampler::Sampler(uint32_t interval_ms, bool managed, bool system_only, SchedulerMode scheduler_mode)
    : data_{}, processes_(sysconf(_SC_CLK_TCK), sysconf(_SC_PAGESIZE)), scheduler_(scheduler_mode),
      system_only_(system_only) {
    data_.host = probeHost();
    data_.pid = static_cast<uint32_t>(getpid());
    data_.interval_ms = interval_ms;
    data_.supports_paths = managed && !system_only;
    data_.session_id = lineFrom("/proc/sys/kernel/random/uuid");
    if (data_.session_id.empty())
        data_.session_id = std::to_string(data_.pid) + "-" + std::to_string(monotonicNs());
}

const Snapshot& Sampler::sample(uint64_t skipped_intervals, const PathTargets& paths) {
    auto& s = data_;
    const auto now = monotonicNs();
    s.monotonic_raw_ns = rawMonotonicNs();
    if (s.seq) s.elapsed_ns = now - s.monotonic_ns;
    ++s.seq;
    s.monotonic_ns = now;
    s.skipped_intervals = skipped_intervals;
    s.system = system_.sample(now);
    s.scheduler = scheduler_.sample();
    s.thread_count = 0;
    s.rss_bytes.reset();
    s.cpu_pct.reset();
    if (system_only_) {
        s.tasks.diagnostics.disabled = true;
        // An empty, incomplete table never confirms the exit of a tracked PID.
        if (const auto self = processes_.sampleSelf(now)) {
            s.rss_bytes = self->rss_bytes;
            s.cpu_pct = self->cpu_pct;
        }
    } else {
        processes_.sampleInto(s.tasks, now, paths);
        for (const auto& process : s.tasks.processes) {
            s.thread_count += process.threads;
            if (static_cast<uint32_t>(process.pid) == s.pid) {
                s.rss_bytes = process.rss_bytes;
                s.cpu_pct = process.cpu_pct;
            }
        }
        if (!s.rss_bytes) {
            s.tasks.diagnostics.self_missing = true;
            s.tasks.complete = false;
        }
    }
    // Mount statistics have their own cadence and an explicit timestamp.
    if (s.seq == 1 || now - s.filesystems_sample_ns >= 10000000000ULL) {
        s.filesystems_sample_ns = now;
        s.storage = scanMounts();
    }
    s.sample_us = (monotonicNs() - now) / 1000;
    return s;
}

} // namespace embwave
