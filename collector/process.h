#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace embwave {

// One collector only sees one boot. A recycled PID must not inherit the
// previous instance's executable path request.
using PathTargets = std::set<std::pair<int, uint64_t>>; // (pid, start_ticks)

struct Process {
    int pid = 0, ppid = 0;
    std::string name, state;
    uint64_t start_ticks = 0, cpu_ticks = 0, threads = 0;
    uint64_t rss_bytes = 0, virt_bytes = 0;
    std::optional<uint32_t> uid; // Effective UID, absent when status is unreadable.
    std::optional<double> cpu_pct; // One fully busy logical CPU is 100%.
    std::optional<std::string> exe_path; // Absent if not requested, empty on read failure.
};

struct ProcessDiagnostics {
    uint64_t vanished = 0, denied = 0, read_error = 0, malformed = 0, capped = 0, duplicate = 0;
    uint64_t uid_missing = 0, path_missing = 0;
    bool scan_failed = false, disabled = false, self_missing = false;
    uint64_t skipped() const {
        return vanished + denied + read_error + malformed + capped + duplicate;
    }
};

struct ProcessScan {
    std::vector<Process> processes;
    // False when the scan was disabled, capped, or an enumerated PID had no usable stat.
    // Missing metadata such as UID does not invalidate the membership list.
    bool complete = false;
    uint64_t skipped = 0;
    ProcessDiagnostics diagnostics;
};

// Each sampler belongs to one boot/session. A sample keeps only the previous
// counters, so a missing process cannot inherit a stale CPU rate on return.
class ProcessSampler {
public:
    // Keep this limit aligned with the maximum accepted by desktop/live_model.cpp.
    static constexpr size_t max_processes = 32768;
    ProcessSampler(long hz, long page_size, std::string proc_root = "/proc",
                   size_t limit = max_processes);
    ProcessScan sample(uint64_t monotonic_ns, const PathTargets &paths = {}) {
        ProcessScan scan;
        sampleInto(scan, monotonic_ns, paths);
        return scan;
    }
    void sampleInto(ProcessScan &scan, uint64_t monotonic_ns, const PathTargets &paths = {});
    std::optional<Process> sampleSelf(uint64_t monotonic_ns);

private:
    struct Counters {
        int pid;
        uint64_t start_ticks, cpu_ticks;
    };
    void updateRates(Process *rows, size_t count, uint64_t monotonic_ns);
    long hz_, page_size_;
    std::string root_;
    size_t limit_;
    uint64_t previous_ns_ = 0;
    std::vector<Counters> previous_;
};

} // namespace embwave
