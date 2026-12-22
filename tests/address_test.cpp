// Link-time syscall stubs for address changes. No host interface is modified.
#include "system.h"

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <linux/rtnetlink.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cerrno>
#include <iostream>

namespace {
int queries = 0, writer = -1;
bool deny = false, failQuery = false;
std::string loopback(const embwave::SystemSample& s) {
    for (const auto& nic : s.interfaces)
        if (nic.name == "lo" && !nic.addresses.empty()) return nic.addresses.front();
    return {};
}
}

extern "C" int __wrap_socket(int family, int, int proto) {
    int fds[2];
    if (deny || family != AF_NETLINK || proto != NETLINK_ROUTE ||
        socketpair(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK, 0, fds) != 0) return -1;
    writer = fds[1];
    return fds[0];
}

extern "C" int __wrap_bind(int, const sockaddr* a, socklen_t) {
    const auto groups = reinterpret_cast<const sockaddr_nl*>(a)->nl_groups;
    return groups == (RTMGRP_LINK | RTMGRP_IPV4_IFADDR | RTMGRP_IPV6_IFADDR) ? 0 : -1;
}

extern "C" int __wrap_getifaddrs(ifaddrs** out) {
    ++queries;
    if (failQuery) return -1;
    static sockaddr_in addr{};
    static ifaddrs nic{};
    static char name[] = "lo";
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(0x7f000000 + queries);
    nic.ifa_name = name;
    nic.ifa_addr = reinterpret_cast<sockaddr*>(&addr);
    *out = &nic;
    return 0;
}
extern "C" void __wrap_freeifaddrs(ifaddrs*) {}

#define CHECK(x) do { if (!(x)) { std::cerr << "address test failed at " << __LINE__ << '\n'; return 1; } } while (false)
int main() {
    constexpr uint64_t second = 1'000'000'000;
    embwave::SystemSampler sampler;
    auto sample = sampler.sample(0);
    if (!sample.network_complete || loopback(sample).empty()) return 77; // restricted procfs
    CHECK(loopback(sample) == "127.0.0.1");
    CHECK(loopback(sampler.sample(second)) == "127.0.0.1");
    CHECK(send(writer, "change", 6, 0) == 6);
    CHECK(loopback(sampler.sample(2 * second)) == "127.0.0.2");
    CHECK(loopback(sampler.sample(31 * second)) == "127.0.0.2");
    CHECK(loopback(sampler.sample(32 * second)) == "127.0.0.3");
    failQuery = true;
    CHECK(send(writer, "change", 6, 0) == 6);
    CHECK(loopback(sampler.sample(33 * second)).empty());
    failQuery = false;
    CHECK(loopback(sampler.sample(34 * second)) == "127.0.0.5");
    close(writer);
    deny = true;
    embwave::SystemSampler restricted;
    CHECK(loopback(restricted.sample(0)) == "127.0.0.6");
    CHECK(loopback(restricted.sample(second)) == "127.0.0.7");
}
