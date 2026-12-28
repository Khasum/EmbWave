// One periodic worker. The four stores and all eight fields execute on every
// frame, regardless of whether an external collector observes any of them.
#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <iostream>
#include <numeric>
#include <pthread.h>
#include <sstream>
#include <string>
#include <vector>

using Word = std::uint64_t;

namespace {
constexpr Word second = 1000000000;
constexpr Word guardNs = 75000;

Word now(clockid_t clock = CLOCK_MONOTONIC) {
    timespec t{};
    if (clock_gettime(clock, &t)) std::abort();
    return Word(t.tv_sec) * second + t.tv_nsec;
}

Word waitUntil(Word release) {
    Word t = now();
    if (release > t + guardNs) {
        const Word target = release - guardNs;
        const timespec ts{time_t(target / second), long(target % second)};
        int rc;
        do { rc = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr); }
        while (rc == EINTR);
        if (rc) std::abort();
    }
    do { t = now(); } while (t < release);
    return t;
}

// The call keeps the snapshot above SP on x86_64. Consume every field and
// do a fixed amount of dependent unsigned arithmetic inside each stage.
__attribute__((noinline))
Word work(const volatile Word &id, const volatile Word &a, const volatile Word &b,
          const volatile Word &c, const volatile Word &d, const volatile Word &e,
          const volatile Word &f, const volatile Word &g) {
    Word x = id + a + b + c + d + e + f + g;
    for (int i = 0; i < 256; ++i) x = (x ^ (x >> 13)) * 2654435761U + 17;
    return x;
}
} // namespace

// Use the same stack-resident fields at four distinct instruction addresses.
#define IMPACT_FIELDS \
    volatile Word frame_id = sequence; \
    volatile Word value1 = sequence + 1, value2 = sequence + 2, value3 = sequence + 3; \
    volatile Word value4 = sequence + 4, value5 = sequence + 5; \
    volatile Word value6 = sequence + 6, value7 = sequence + 7

extern "C" __attribute__((noinline, no_icf))
Word receive_frame(volatile Word &received, Word sequence) {
    IMPACT_FIELDS;
    received = sequence;
    asm volatile("" ::: "memory"); // Keep the source store separate from work() argument setup.
    return work(frame_id, value1, value2, value3, value4, value5, value6, value7);
}

extern "C" __attribute__((noinline, no_icf))
Word parse_frame(volatile Word &parsed, Word sequence) {
    IMPACT_FIELDS;
    parsed = sequence;
    asm volatile("" ::: "memory");
    return work(frame_id, value1, value2, value3, value4, value5, value6, value7);
}

extern "C" __attribute__((noinline, no_icf))
Word process_frame(volatile Word &processed, Word sequence) {
    IMPACT_FIELDS;
    processed = sequence;
    asm volatile("" ::: "memory");
    return work(frame_id, value1, value2, value3, value4, value5, value6, value7);
}

extern "C" __attribute__((noinline, no_icf))
Word send_frame(volatile Word &sent, Word sequence) {
    IMPACT_FIELDS;
    sent = sequence;
    asm volatile("" ::: "memory");
    return work(frame_id, value1, value2, value3, value4, value5, value6, value7);
}
#undef IMPACT_FIELDS

namespace {
void distribution(const char *name, std::vector<Word> &values, Word n) {
    values.resize(n);
    std::sort(values.begin(), values.end());
    const auto rank = [&](Word p) {return values[(n * p + 999) / 1000 - 1];};
    const double mean = std::accumulate(values.begin(), values.end(), 0.0) / n;
    std::cout << ",\"" << name << "\":{\"mean\":" << mean
              << ",\"p50\":" << rank(500) << ",\"p95\":" << rank(950)
              << ",\"p99\":" << rank(990) << ",\"p999\":" << rank(999)
              << ",\"max\":" << values.back() << '}';
}

bool run(Word hz, Word slots, bool stream = false) {
    if ((hz != 1000 && hz != 5000 && hz != 10000) || !slots || slots > hz * 120) return false;
    const Word period = second / hz;
    std::vector<Word> service(stream ? 0 : slots), response(service), wake(service);
    Word count = 0, missed = 0, checksum = 0;
    volatile Word result = 0;
    const auto cpu = now(CLOCK_PROCESS_CPUTIME_ID);
    const auto origin = now();
    for (Word slot = 0; slot < slots; ++slot) {
        const Word begin = waitUntil(origin + slot * period);
        // A late wake supersedes all elapsed slots. No backlog replay.
        slot = (begin - origin) / period;
        if (slot >= slots) break;
        const Word release = origin + slot * period;
        const Word id = count + 1;
        checksum += receive_frame(result, id);
        checksum += parse_frame(result, result);
        checksum += process_frame(result, result);
        checksum += send_frame(result, result);
        const Word end = now();
        if (result != id) std::abort();
        if (!stream) {
            service[count] = end - begin;
            response[count] = end - release;
            wake[count] = begin - release;
        }
        ++count;
        if (end > release + period) {
            ++missed;
            // The next release must occur on or after this frame finishes.
            slot = (end - origin - 1) / period;
        }
    }
    const auto end = waitUntil(origin + slots * period);
    const auto cpuNs = now(CLOCK_PROCESS_CPUTIME_ID) - cpu;
    if (!count) return false;
    std::cout << "{\"hz\":" << hz << ",\"scheduled\":" << slots << ",\"completed\":" << count
              << ",\"skipped\":" << slots - count << ",\"missed\":" << missed
              << ",\"start_ns\":" << origin << ",\"elapsed_ns\":" << end - origin
              << ",\"cpu_ns\":" << cpuNs << ",\"checksum\":" << checksum;
    if (!stream) {
        distribution("service_ns", service, count);
        distribution("response_ns", response, count);
        distribution("wake_ns", wake, count);
    }
    std::cout << '}' << std::endl;
    return true;
}
} // namespace

int main(int argc, char **argv) {
    if (pthread_setname_np(pthread_self(), "ew-impact")) return 1;
    std::cout.precision(12);
    if (argc == 3 && !std::strcmp(argv[1], "--stream")) {
        char *tail = nullptr;
        const Word hz = std::strtoull(argv[2], &tail, 10);
        if (*tail) return 2;
        return run(hz, hz * 120, true) ? 0 : 2;
    }
    if (argc != 1) return 2;
    std::cout << "ready" << std::endl;
    std::string line;
    while (std::getline(std::cin, line)) {
        std::istringstream input(line);
        std::string command, extra;
        Word hz, slots;
        if (!(input >> command >> hz >> slots) || command != "run" || input >> extra ||
            !run(hz, slots)) return 2;
    }
    return 0;
}
