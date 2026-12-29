#pragma once

#include <string_view>

#include "mounts.h"
#include "process.h"
#include "scheduler.h"
#include "system.h"

namespace embwave {

struct Host {
    std::string arch, hostname, boot_id, kernel, os, cpu_model, board;
    long clock_ticks = 0, page_size = 0;
};

struct Snapshot {
    Host host;
    std::string session_id;
    uint64_t seq = 0, monotonic_ns = 0;
    std::optional<uint64_t> elapsed_ns, monotonic_raw_ns;
    uint32_t interval_ms = 0;
    uint32_t pid = 0;
    std::optional<uint64_t> rss_bytes;
    std::optional<double> cpu_pct;
    uint64_t sample_us = 0, skipped_intervals = 0;
    uint64_t thread_count = 0, filesystems_sample_ns = 0;
    bool supports_paths = false;
    SystemSample system;
    ProcessScan tasks;
    MountScan storage;
    SchedulerData scheduler;
};

uint64_t monotonicNs();

class Sampler {
public:
    explicit Sampler(uint32_t interval_ms, bool managed = false, bool system_only = false,
                     SchedulerMode scheduler_mode = SchedulerMode::Off);
    const Snapshot& sample(uint64_t skipped_intervals, const PathTargets& paths = {});
private:
    Snapshot data_;
    SystemSampler system_;
    ProcessSampler processes_;
    SchedulerSampler scheduler_;
    bool system_only_;
};

enum class Format { JsonLines, Protobuf };
inline constexpr size_t max_frame_bytes = 16 * 1024 * 1024;
std::string encode(const Snapshot& snapshot, Format format);
std::string jsonString(std::string_view value);

} // namespace embwave
