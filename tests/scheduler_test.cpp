#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

#include <linux/perf_event.h>
#include <sys/mman.h>
#include <unistd.h>

#define private public
#include "scheduler.h"
#undef private
#include "sampler.h"

#define CHECK(expr) do { if (!(expr)) { std::cerr << "check failed at " << __LINE__ << ": " << #expr << '\n'; return 1; } } while (false)

namespace {

void appendBytes(std::vector<unsigned char> &out, const void *data, size_t size) {
    const auto *bytes = static_cast<const unsigned char *>(data);
    out.insert(out.end(), bytes, bytes + size);
}

void appendU32(std::vector<unsigned char> &out, uint32_t value) {
    appendBytes(out, &value, sizeof(value));
}

void appendU64(std::vector<unsigned char> &out, uint64_t value) {
    appendBytes(out, &value, sizeof(value));
}

std::vector<unsigned char> makeRecord(uint32_t type, const std::vector<unsigned char> &payload) {
    perf_event_header header{};
    header.type = type;
    header.size = static_cast<uint16_t>(sizeof(header) + payload.size());
    std::vector<unsigned char> record(header.size);
    std::memcpy(record.data(), &header, sizeof(header));
    std::memcpy(record.data() + sizeof(header), payload.data(), payload.size());
    return record;
}

std::vector<unsigned char> makeSample(uint64_t timestamp, uint32_t cpu,
                                      uint32_t prevPid, uint32_t nextPid,
                                      const char *prevComm, const char *nextComm) {
    std::vector<unsigned char> raw(64, 0);
    std::memcpy(raw.data() + 8, prevComm, std::min<size_t>(std::strlen(prevComm), 15));
    std::memcpy(raw.data() + 24, &prevPid, sizeof(prevPid));
    std::memcpy(raw.data() + 40, nextComm, std::min<size_t>(std::strlen(nextComm), 15));
    std::memcpy(raw.data() + 56, &nextPid, sizeof(nextPid));

    std::vector<unsigned char> payload;
    appendU32(payload, 0); // PERF_SAMPLE_TID pid
    appendU32(payload, 0); // PERF_SAMPLE_TID tid
    appendU64(payload, timestamp);
    appendU32(payload, cpu);
    appendU32(payload, 0); // PERF_SAMPLE_CPU reserved word
    appendU32(payload, static_cast<uint32_t>(raw.size()));
    payload.insert(payload.end(), raw.begin(), raw.end());
    return makeRecord(PERF_RECORD_SAMPLE, payload);
}

std::vector<unsigned char> makeLost(uint64_t count) {
    std::vector<unsigned char> payload(16, 0);
    std::memcpy(payload.data() + 8, &count, sizeof(count));
    return makeRecord(PERF_RECORD_LOST, payload);
}

std::vector<unsigned char> makeTruncated() {
    perf_event_header header{};
    header.type = PERF_RECORD_SAMPLE;
    header.size = static_cast<uint16_t>(sizeof(header) + 4);
    std::vector<unsigned char> record(header.size, 0);
    std::memcpy(record.data(), &header, sizeof(header));
    return record;
}

bool attachRing(embwave::SchedulerSampler &sampler, uint32_t cpu,
                const std::vector<std::vector<unsigned char>> &records) {
    const long pageValue = sysconf(_SC_PAGESIZE);
    if (pageValue <= 0) return false;
    const size_t page = static_cast<size_t>(pageValue);
    const size_t ringSize = page;
    const size_t mappingSize = page + ringSize;
    void *mapping = mmap(nullptr, mappingSize, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mapping == MAP_FAILED) return false;
    auto *meta = static_cast<perf_event_mmap_page *>(mapping);
    meta->data_offset = page;
    meta->data_size = ringSize;
    meta->data_tail = 0;
    size_t total = 0;
    auto *data = static_cast<unsigned char *>(mapping) + page;
    for (const auto &record : records) {
        if (record.empty() || total + record.size() > ringSize) {
            munmap(mapping, mappingSize);
            return false;
        }
        std::memcpy(data + total, record.data(), record.size());
        total += record.size();
    }
    meta->data_head = total;
    embwave::SchedulerSampler::PerfRing ring;
    ring.fd = -1;
    ring.mapping = mapping;
    ring.mapping_size = mappingSize;
    ring.data_offset = page;
    ring.data_size = ringSize;
    ring.cpu = cpu;
    sampler.perf_rings_.push_back(std::move(ring));
    return true;
}

void enableSyntheticPerf(embwave::SchedulerSampler &sampler) {
    sampler.capability_.backend = "perf";
    sampler.capability_.supported = true;
    sampler.capability_.status = "synthetic perf ring";
}

} // namespace

int main() {
    using namespace embwave;
    SchedulerSwitch change;
    CHECK(parseTraceSwitchLine(" kworker/0:1-42  [003] .... 123.456789: sched_switch: prev_comm=worker prev_pid=42 prev_prio=120 prev_state=R ==> next_comm=idle next_pid=0 next_prio=120", change));
    CHECK(change.timestamp_ns == 123456789000ULL && change.cpu == 3);
    CHECK(change.prev_pid == 42 && change.next_pid == 0);
    CHECK(change.prev_comm == "worker" && change.next_comm == "idle" && change.prev_state == "R");
    CHECK(!parseTraceSwitchLine("not a scheduler event", change));

    const SchedulerSampler off(SchedulerMode::Off);
    CHECK(!off.capability().supported && off.capability().backend == "off");
    CHECK(off.capability().status.find("未启用") != std::string::npos);
    SchedulerSampler perf(SchedulerMode::Perf);
    CHECK(!perf.capability().supported && perf.capability().backend == "perf");
    CHECK(!perf.capability().status.empty());
    const auto unsupported = perf.sample();
    CHECK(unsupported.backend == "perf" && unsupported.events.empty());

    const auto sampleRecord = makeSample(1234, 7, 41, 42, "before", "after");
    const auto *sampleHeader = reinterpret_cast<const perf_event_header *>(sampleRecord.data());
    SchedulerSwitch parsedSample;
    CHECK(parsePerfSamplePayload(std::string_view(reinterpret_cast<const char *>(sampleRecord.data() + sizeof(*sampleHeader)), sampleRecord.size() - sizeof(*sampleHeader)), 7, parsedSample));
    CHECK(parsedSample.timestamp_ns == 1234 && parsedSample.cpu == 7);
    CHECK(parsedSample.prev_pid == 41 && parsedSample.next_pid == 42);
    CHECK(parsedSample.prev_comm == "before" && parsedSample.next_comm == "after");
    uint64_t syntheticLost = 0;
    const auto lostRecord = makeLost(9);
    CHECK(parsePerfLostRecord(std::string_view(reinterpret_cast<const char *>(lostRecord.data()), lostRecord.size()), syntheticLost));
    CHECK(syntheticLost == 9);
    const auto truncatedRecord = makeTruncated();
    CHECK(!parsePerfSamplePayload(std::string_view(reinterpret_cast<const char *>(truncatedRecord.data() + sizeof(perf_event_header)), truncatedRecord.size() - sizeof(perf_event_header)), 0, parsedSample));
    SchedulerSampler synthetic;
    enableSyntheticPerf(synthetic);
    CHECK(attachRing(synthetic, 3, {
        makeSample(300, 3, 29, 30, "prev3", "cpu3-a"),
        makeSample(400, 3, 30, 31, "cpu3-a", "cpu3-b")
    }));
    CHECK(attachRing(synthetic, 1, {
        makeSample(100, 1, 9, 10, "prev1", "cpu1-a"),
        makeSample(200, 1, 10, 11, "cpu1-a", "cpu1-b"),
        makeLost(5)
    }));
    CHECK(attachRing(synthetic, 2, {
        makeSample(100, 2, 19, 20, "prev2", "cpu2-a"),
        makeSample(200, 2, 20, 21, "cpu2-a", "cpu2-b")
    }));
    const auto data = synthetic.sample();
    CHECK(data.events_seen == 6);
    CHECK(data.lost_events == 5);
    CHECK(data.parse_errors == 0);
    CHECK(data.events.size() == 3);
    CHECK(data.events[0].start_ns == 100 && data.events[0].end_ns == 200 && data.events[0].cpu == 1);
    CHECK(data.events[0].pid == 10 && data.events[0].comm == "cpu1-a");
    CHECK(data.events[1].start_ns == 100 && data.events[1].end_ns == 200 && data.events[1].cpu == 2);
    CHECK(data.events[1].pid == 20 && data.events[1].comm == "cpu2-a");
    CHECK(data.events[2].start_ns == 300 && data.events[2].end_ns == 400 && data.events[2].cpu == 3);
    CHECK(data.events[2].pid == 30 && data.events[2].comm == "cpu3-a");
    CHECK(data.events[0].source == "perf:sched_switch");

    SchedulerSampler malformed;
    enableSyntheticPerf(malformed);
    CHECK(attachRing(malformed, 0, {makeTruncated()}));
    const auto bad = malformed.sample();
    CHECK(bad.events_seen == 0 && bad.events.empty());
    CHECK(bad.parse_errors == 1);
    return 0;
}
