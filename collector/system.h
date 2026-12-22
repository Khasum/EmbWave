#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace embwave {

// Kernel order in /proc/stat. Guest ticks are already included in user/nice.
inline constexpr std::array<const char*, 8> cpu_fields{
    "user", "nice", "system", "idle", "iowait", "irq", "softirq", "steal"
};

struct CpuSample {
    std::string name; // "cpu" for the aggregate, "cpuN" for a logical CPU
    std::array<uint64_t, 8> ticks{};
    std::optional<double> busy_pct;
    std::optional<std::array<double, 8>> pct;
};

struct MemorySample {
    std::optional<uint64_t> total_bytes, available_bytes, used_bytes, cached_bytes;
    std::optional<uint64_t> swap_total_bytes, swap_free_bytes, swap_used_bytes;
};

struct NetCounters {
    uint64_t bytes = 0, packets = 0, errors = 0, dropped = 0;
    std::optional<double> bytes_per_sec;
};

struct NetSample {
    std::string name;
    std::optional<uint32_t> ifindex;
    std::string operstate; // empty when unavailable
    std::vector<std::string> addresses; // numeric IPv4/IPv6, when visible
    NetCounters rx, tx;
};

struct SystemSample {
    std::optional<double> uptime_sec;
    std::optional<std::array<double, 3>> load;
    std::vector<CpuSample> cpus;
    std::optional<uint32_t> online_cpus;
    MemorySample memory;
    std::vector<NetSample> interfaces;
    bool cpu_complete = false, network_complete = false;
};

class SystemSampler {
public:
    SystemSampler();
    ~SystemSampler();
    SystemSampler(const SystemSampler&) = delete;
    SystemSampler& operator=(const SystemSampler&) = delete;
    // Alternate roots allow tests to replay procfs/sysfs snapshots.
    SystemSampler(std::string proc_root, std::string sys_root);
    SystemSample sample(uint64_t monotonic_ns);

private:
    std::string proc_ = "/proc", sys_ = "/sys";
    std::vector<CpuSample> last_cpus_;
    std::vector<NetSample> last_interfaces_;
    std::optional<uint64_t> last_ns_;
    int address_events_ = -1;
    std::optional<uint64_t> addresses_ns_;
    void addresses(SystemSample& out, uint64_t now);
};

} // namespace embwave
