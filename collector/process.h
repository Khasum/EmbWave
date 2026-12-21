#pragma once

#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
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

struct ProcessScan {
    std::vector<Process> processes;
    // False when /proc enumeration failed or an enumerated PID had no usable stat.
    // Missing metadata such as UID does not invalidate the membership list.
    bool complete = false;
    uint64_t skipped = 0;
};

// Each sampler belongs to one boot/session. A sample keeps only the previous
// counters, so a missing process cannot inherit a stale CPU rate on return.
class ProcessSampler {
public:
    ProcessSampler(long hz, long page_size, std::string proc_root = "/proc");
    ProcessScan sample(uint64_t monotonic_ns, const PathTargets &paths = {});

private:
    struct Counters {
        uint64_t start_ticks, cpu_ticks;
    };
    long hz_, page_size_;
    std::string root_;
    uint64_t previous_ns_ = 0;
    std::unordered_map<int, Counters> previous_;
};

} // namespace embwave
