#include "system.h"

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
namespace fs = std::filesystem;

struct Fixture {
    char name[64] = "/tmp/embwave-system-test-XXXXXX";
    fs::path root;

    Fixture() {
        if (!mkdtemp(name)) throw std::runtime_error("cannot create fixture");
        root = name;
        fs::create_directories(root / "proc/net");
        fs::create_directories(root / "sys/class/net/eth0");
    }
    ~Fixture() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
    void put(const char* file, const std::string& text) {
        std::ofstream out(root / file);
        out.exceptions(std::ios::badbit | std::ios::failbit);
        out << text;
    }
    void nic(uint64_t rx, uint64_t tx, const std::string& more = {}) {
        put("proc/net/dev", "Inter-| Receive | Transmit\n"
                            " face |bytes packets errs drop fifo frame compressed multicast"
                            "|bytes packets errs drop fifo colls carrier compressed\n"
                            "  eth0: " + std::to_string(rx) + " 42 2 3 4 5 6 7 " +
                            std::to_string(tx) + " 77 8 9 10 11 12 13\n" + more);
    }
};

bool closeTo(std::optional<double> value, double expected) {
    return value && std::fabs(*value - expected) < 1e-6;
}

} // namespace

#define CHECK(test) do { if (!(test)) { std::cerr << __LINE__ << " failed: " #test "\n"; return 1; } } while (false)

int main() {
    Fixture f;
    embwave::SystemSampler sampler((f.root / "proc").string(), (f.root / "sys").string());
    f.put("proc/uptime", "812.50 999.00\n");
    f.put("proc/loadavg", "0.05 2.30 1.25 3/123 4321\n");
    f.put("proc/meminfo", "MemTotal: 16384 kB\nMemFree: 8 kB\nMemAvailable: 8192 kB\n"
                         "Cached: 4096 kB\nSwapCached: 12 kB\nSwapTotal: 0 kB\nSwapFree: 0 kB\n");
    f.put("proc/stat", "cpu   100 100 100 100 100 100 100 100 0 0\n"
                       "cpu0  100 100 100 100 100 100 100 100 0 0\nintr 100 0\n");
    f.put("sys/class/net/eth0/ifindex", "3\n");
    f.put("sys/class/net/eth0/operstate", "up\n");
    constexpr uint64_t base = 1ULL << 33;
    f.nic(base, 256, "  lo: 72 1 0 0 0 0 0 0 72 1 0 0 0 0 0 0\n");
    const auto first = sampler.sample(0);
    CHECK(first.uptime_sec == 812.5);
    CHECK(first.load && first.load->at(1) == 2.3 && first.load->at(2) == 1.25);
    CHECK(first.memory.total_bytes == 16384 * 1024 && first.memory.available_bytes == 8192 * 1024);
    CHECK(first.memory.used_bytes == 8192 * 1024 && first.memory.cached_bytes == 4096 * 1024);
    CHECK(first.memory.swap_total_bytes == 0 && first.memory.swap_used_bytes == 0);
    CHECK(first.cpu_complete && first.online_cpus == 1 && first.cpus.size() == 2);
    CHECK(!first.cpus[0].busy_pct && !first.cpus[1].pct);
    CHECK(first.network_complete && first.interfaces.size() == 2);
    const auto& nic = first.interfaces[0];
    CHECK(nic.name == "eth0" && nic.ifindex == 3 && nic.operstate == "up");
    CHECK(nic.rx.bytes == base && nic.rx.packets == 42 && nic.rx.errors == 2 && nic.rx.dropped == 3);
    CHECK(nic.tx.bytes == 256 && nic.tx.packets == 77 && nic.tx.errors == 8 && nic.tx.dropped == 9);
    CHECK(!nic.rx.bytes_per_sec && !nic.tx.bytes_per_sec);
    CHECK(first.interfaces[1].name == "lo" && !first.interfaces[1].ifindex);

    f.put("proc/stat", "cpu 120 105 120 130 110 105 108 102 20 5\n"
                       "cpu0 120 105 120 130 110 105 108 102 20 5\n");
    f.nic(base + 112500000, 256);
    const auto next = sampler.sample(300000000);
    CHECK(next.cpus[0].ticks[6] == 108 && next.cpus[1].pct && next.cpus[1].pct->at(6) == 8.0);
    CHECK(next.cpus[0].busy_pct == 60.0 && next.cpus[1].busy_pct == 60.0);
    CHECK(next.interfaces.size() == 1);
    CHECK(closeTo(next.interfaces[0].rx.bytes_per_sec, 375000000));
    CHECK(closeTo(*next.interfaces[0].rx.bytes_per_sec * 8 / 1000000, 3000));
    CHECK(closeTo(next.interfaces[0].tx.bytes_per_sec, 0));

    // Independent resets, a missing MemAvailable and a genuine nonzero swap.
    f.put("proc/stat", "cpu 130 105 120 130 109 105 108 102\n"
                       "cpu0 130 105 120 130 109 105 108 102\n");
    f.put("proc/meminfo", "MemTotal: 4096 kB\nMemFree: 134 kB\n"
                         "Cached: 18446744073709551615 kB\nSwapTotal: 8192 kB\nSwapFree: 32 kB\n");
    f.nic(0, 456);
    const auto reset = sampler.sample(800000000);
    CHECK(!reset.cpus[0].busy_pct && !reset.cpus[1].pct);
    CHECK(!reset.memory.cached_bytes && !reset.memory.used_bytes && !reset.memory.available_bytes);
    CHECK(reset.memory.swap_used_bytes == (8192 - 32) * 1024);
    CHECK(!reset.interfaces[0].rx.bytes_per_sec && closeTo(reset.interfaces[0].tx.bytes_per_sec, 400));

    // Adding a CPU invalidates aggregate only. Interface names may be reused.
    f.put("proc/stat", "cpu 145 106 120 145 109 105 108 102\n"
                       "cpu0 140 105 120 140 109 105 108 102\n"
                       "cpu2 5 1 0 5 0 0 0 0\n");
    f.put("sys/class/net/eth0/ifindex", "5\n");
    f.nic(200, 500);
    const auto added = sampler.sample(1800000000);
    CHECK(added.online_cpus == 2 && !added.cpus[0].busy_pct);
    CHECK(added.cpus[1].busy_pct == 50.0 && !added.cpus[2].pct);
    CHECK(!added.interfaces[0].rx.bytes_per_sec && !added.interfaces[0].tx.bytes_per_sec);
    const auto zero = sampler.sample(2800000000);
    CHECK(!zero.cpus[0].pct && !zero.cpus[1].busy_pct);
    CHECK(zero.interfaces[0].rx.bytes_per_sec == 0);

    // A malformed row is not equivalent to an empty scan. Other rows remain useful.
    f.put("proc/stat", "cpu 155 106 120 145 109 105 108 102\ncpu0 1 2 3 x 5 6 7 8\n"
                       "cpu2 5 1 0 9 0 0 0 0\n");
    f.put("proc/uptime", "-1 2\n");
    f.put("proc/loadavg", "0.12 x 4\n");
    f.put("proc/meminfo", "MemTotal: 0 kB\nMemAvailable: 100 kB\nSwapFree: 0 kB\n");
    f.nic(300, 501, "eth1: 2 3\n");
    const auto partial = sampler.sample(3800000000ULL);
    CHECK(!partial.cpu_complete && !partial.online_cpus && partial.cpus.size() == 2);
    CHECK(!partial.cpus[0].busy_pct && partial.cpus[1].busy_pct == 0);
    CHECK(!partial.network_complete && partial.interfaces.size() == 1);
    CHECK(partial.interfaces[0].rx.bytes_per_sec == 100);
    CHECK(!partial.uptime_sec && !partial.load && !partial.memory.used_bytes && !partial.memory.swap_used_bytes);

    fs::remove(f.root / "proc/stat");
    fs::remove(f.root / "proc/net/dev");
    const auto missing = sampler.sample(4800000000ULL);
    CHECK(!missing.cpu_complete && missing.cpus.empty() && !missing.network_complete && missing.interfaces.empty());
    f.nic(400, 502);
    f.put("proc/stat", "cpu 165 106 120 145 109 105 108 102\ncpu2 15 1 0 9 0 0 0 0\n");
    const auto recovered = sampler.sample(5800000000ULL);
    CHECK(recovered.cpu_complete && recovered.network_complete);
    CHECK(!recovered.cpus[1].busy_pct && !recovered.interfaces[0].rx.bytes_per_sec);
    f.nic(500, 503);
    f.put("proc/stat", "cpu 175 106 120 145 109 105 108 102\ncpu2 25 1 0 9 0 0 0 0\n");
    const auto stale = sampler.sample(5800000000ULL);
    CHECK(!stale.cpus[1].busy_pct && !stale.interfaces[0].tx.bytes_per_sec);
    return 0;
}
