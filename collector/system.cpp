#include "system.h"

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <linux/rtnetlink.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <charconv>
#include <cerrno>
#include <cmath>
#include <fstream>
#include <limits>
#include <locale>
#include <memory>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace embwave {
namespace {

constexpr std::string_view spaces = " \t\r\n";

std::string_view word(std::string_view& line) {
    const auto start = line.find_first_not_of(spaces);
    if (start == line.npos) return {};
    line.remove_prefix(start);
    const auto field = line.substr(0, line.find_first_of(spaces));
    line.remove_prefix(field.size());
    return field;
}

template<class T>
bool decimal(std::string_view token, T& value) {
    if (token.empty()) return false;
    const auto end = token.data() + token.size();
    const auto result = std::from_chars(token.data(), end, value, 10);
    return result.ec == std::errc{} && result.ptr == end;
}

template<size_t N>
bool readTicks(std::string_view fields, std::array<uint64_t, N>& ticks) {
    for (auto& value : ticks)
        if (!decimal(word(fields), value)) return false;
    return true;
}

void cpuRates(CpuSample& now, const CpuSample& old) {
    std::array<double, 8> delta;
    double sum = 0;
    for (size_t i = 0; i < delta.size(); ++i) {
        if (now.ticks[i] < old.ticks[i]) return;
        delta[i] = static_cast<double>(now.ticks[i] - old.ticks[i]);
        sum += delta[i];
    }
    if (!sum) return;
    now.busy_pct = (sum - delta[3] - delta[4]) * 100.0 / sum;
    for (auto& part : delta) part = part * 100.0 / sum;
    now.pct = delta;
}

void readCpus(const std::string& path, const std::vector<CpuSample>& previous, SystemSample& out) {
    std::ifstream in(path);
    std::string line;
    bool valid = true;
    std::unordered_set<std::string> names;
    while (std::getline(in, line)) {
        std::string_view fields(line);
        const auto name = word(fields);
        if (name.substr(0, 3) != "cpu") break;
        uint32_t index;
        CpuSample cpu;
        cpu.name = std::string(name);
        if ((name != "cpu" && !decimal(name.substr(3), index)) ||
            !readTicks(fields, cpu.ticks) || !names.insert(cpu.name).second) {
            valid = false;
            continue;
        }
        out.cpus.push_back(std::move(cpu));
    }
    out.cpu_complete = valid && !in.bad() && names.count("cpu") && names.size() > 1;
    if (out.cpu_complete) out.online_cpus = static_cast<uint32_t>(names.size() - 1);

    std::unordered_map<std::string_view, const CpuSample*> old;
    for (const auto& cpu : previous) old.emplace(cpu.name, &cpu);
    const bool sameSet = out.cpu_complete && old.size() == names.size() &&
        std::all_of(names.begin(), names.end(), [&](const auto& name) { return old.count(name); });
    for (auto& cpu : out.cpus) {
        // Rebuild the aggregate baseline on core hotplug, even if the totals increased.
        if (cpu.name == "cpu" && !sameSet) continue;
        const auto found = old.find(cpu.name);
        if (found != old.end()) cpuRates(cpu, *found->second);
    }
}

MemorySample readMemory(const std::string& path) {
    std::ifstream in(path);
    std::string line;
    MemorySample memory;
    while (std::getline(in, line)) {
        std::string_view fields(line);
        const auto key = word(fields);
        std::optional<uint64_t>* dest;
        if (key == "MemTotal:") dest = &memory.total_bytes;
        else if (key == "MemAvailable:") dest = &memory.available_bytes;
        else if (key == "Cached:") dest = &memory.cached_bytes;
        else if (key == "SwapTotal:") dest = &memory.swap_total_bytes;
        else if (key == "SwapFree:") dest = &memory.swap_free_bytes;
        else continue;
        uint64_t kib;
        if (decimal(word(fields), kib) && word(fields) == "kB" &&
            kib <= std::numeric_limits<uint64_t>::max() / 1024) *dest = kib * 1024;
    }
    if (memory.total_bytes && memory.available_bytes && *memory.total_bytes >= *memory.available_bytes)
        memory.used_bytes = *memory.total_bytes - *memory.available_bytes;
    if (memory.swap_total_bytes && memory.swap_free_bytes && *memory.swap_total_bytes >= *memory.swap_free_bytes)
        memory.swap_used_bytes = *memory.swap_total_bytes - *memory.swap_free_bytes;
    return memory;
}

bool addAddresses(std::vector<NetSample>& interfaces) {
    ifaddrs* list = nullptr;
    if (getifaddrs(&list) != 0) return false;
    std::unique_ptr<ifaddrs, decltype(&freeifaddrs)> cleanup(list, freeifaddrs);
    for (auto* it = list; it; it = it->ifa_next) {
        if (!it->ifa_addr || !it->ifa_name) continue;
        const int family = it->ifa_addr->sa_family;
        const void* addr;
        if (family == AF_INET)
            addr = &reinterpret_cast<const sockaddr_in*>(it->ifa_addr)->sin_addr;
        else if (family == AF_INET6)
            addr = &reinterpret_cast<const sockaddr_in6*>(it->ifa_addr)->sin6_addr;
        else continue;
        char text[INET6_ADDRSTRLEN];
        if (!inet_ntop(family, addr, text, sizeof text)) continue;
        for (auto& nic : interfaces) {
            if (nic.name == it->ifa_name) {
                nic.addresses.emplace_back(text);
                break;
            }
        }
    }
    return true;
}

void netRate(NetCounters& now, const NetCounters& old, double elapsed) {
    if (now.bytes < old.bytes || now.packets < old.packets ||
        now.errors < old.errors || now.dropped < old.dropped) return;
    now.bytes_per_sec = static_cast<double>(now.bytes - old.bytes) / elapsed;
}

void readNetwork(const std::string& path, const std::string& sys,
                 const std::vector<NetSample>& previous, double elapsed, SystemSample& out) {
    std::ifstream in(path);
    std::string line;
    if (!std::getline(in, line) || line.find("Receive") == line.npos ||
        !std::getline(in, line) || line.find("bytes") == line.npos) return;
    bool valid = true;
    std::unordered_set<std::string> names;
    while (std::getline(in, line)) {
        const auto colon = line.rfind(':');
        std::string_view label = std::string_view(line).substr(0, colon);
        const auto name = word(label);
        std::array<uint64_t, 16> data;
        if (colon == line.npos || name.empty() || !word(label).empty() ||
            name == "." || name == ".." || name.find('/') != name.npos ||
            !readTicks(std::string_view(line).substr(colon + 1), data) || !names.emplace(name).second) {
            valid = false;
            continue;
        }
        NetSample nic;
        nic.name = std::string(name);
        nic.rx = {data[0], data[1], data[2], data[3], std::nullopt};
        nic.tx = {data[8], data[9], data[10], data[11], std::nullopt};

        const auto dir = sys + "/class/net/" + nic.name + "/";
        std::string index;
        uint32_t id;
        if (std::ifstream(dir + "ifindex") >> index && decimal(index, id) && id) nic.ifindex = id;
        std::ifstream(dir + "operstate") >> nic.operstate;

        if (elapsed > 0) {
            for (const auto& old : previous) {
                if (old.name != nic.name || old.ifindex != nic.ifindex || old.operstate != nic.operstate)
                    continue;
                netRate(nic.rx, old.rx, elapsed);
                netRate(nic.tx, old.tx, elapsed);
                break;
            }
        }
        out.interfaces.push_back(std::move(nic));
    }
    out.network_complete = valid && !in.bad();
}

bool nonnegative(double value) {
    return std::isfinite(value) && value >= 0;
}

} // namespace

SystemSampler::SystemSampler() : SystemSampler("/proc", "/sys") {}

SystemSampler::SystemSampler(std::string proc_root, std::string sys_root)
    : proc_(std::move(proc_root)), sys_(std::move(sys_root)) {
    if (proc_ != "/proc" || sys_ != "/sys") return;
    // getifaddrs opens a netlink socket per call. Subscribe once so an
    // unchanged interface table need not be enumerated on every sample.
    const int fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC | SOCK_NONBLOCK, NETLINK_ROUTE);
    if (fd < 0) return;
    sockaddr_nl nl{};
    nl.nl_family = AF_NETLINK;
    nl.nl_groups = RTMGRP_LINK | RTMGRP_IPV4_IFADDR | RTMGRP_IPV6_IFADDR;
    if (bind(fd, reinterpret_cast<const sockaddr*>(&nl), sizeof(nl)) == 0)
        address_events_ = fd;
    else
        close(fd);
}

SystemSampler::~SystemSampler() {
    if (address_events_ >= 0) close(address_events_);
}

void SystemSampler::addresses(SystemSample& out, uint64_t now) {
    // A restricted container can deny subscriptions. Preserve polling there.
    bool refresh = address_events_ < 0 || !addresses_ns_ || now <= *addresses_ns_ ||
        now - *addresses_ns_ >= 30'000'000'000ULL || !out.network_complete;
    // We only need an invalidation signal, not the contents. Limit work even
    // under a link-event storm. ENOBUFS and other errors force a full refresh.
    for (int i = 0; address_events_ >= 0 && i < 64; ++i) {
        char byte;
        const auto n = recv(address_events_, &byte, 1, MSG_DONTWAIT);
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
        refresh = true;
        if (n <= 0) break;
    }
    if (!refresh && std::equal(out.interfaces.begin(), out.interfaces.end(),
            last_interfaces_.begin(), last_interfaces_.end(), [](const auto& a, const auto& b) {
                return a.name == b.name && a.ifindex == b.ifindex && a.operstate == b.operstate;
            })) {
        for (size_t i = 0; i < out.interfaces.size(); ++i)
            out.interfaces[i].addresses = std::move(last_interfaces_[i].addresses);
        return;
    }
    addresses_ns_.reset();
    if (addAddresses(out.interfaces) && out.network_complete) addresses_ns_ = now;
}

SystemSample SystemSampler::sample(uint64_t monotonic_ns) {
    SystemSample out;
    double elapsed = 0;
    if (last_ns_ && monotonic_ns > *last_ns_)
        elapsed = static_cast<double>(monotonic_ns - *last_ns_) / 1e9;
    else
        last_cpus_.clear();

    readCpus(proc_ + "/stat", last_cpus_, out);
    readNetwork(proc_ + "/net/dev", sys_, last_interfaces_, elapsed, out);
    if (proc_ == "/proc" && sys_ == "/sys") addresses(out, monotonic_ns);
    last_ns_ = monotonic_ns;
    last_cpus_ = out.cpus;
    last_interfaces_ = out.interfaces;

    out.memory = readMemory(proc_ + "/meminfo");

    std::ifstream uptime(proc_ + "/uptime");
    uptime.imbue(std::locale::classic());
    double seconds;
    if (uptime >> seconds && nonnegative(seconds)) out.uptime_sec = seconds;

    std::ifstream load(proc_ + "/loadavg");
    load.imbue(std::locale::classic());
    std::array<double, 3> values;
    if (load >> values[0] >> values[1] >> values[2] &&
        std::all_of(values.begin(), values.end(), nonnegative)) out.load = values;
    return out;
}

} // namespace embwave
