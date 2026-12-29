#include "sampler.h"
#include <fstream>
#include <iostream>
#include <limits>

#define CHECK(expr) do { if (!(expr)) { std::cerr << "check failed at " << __LINE__ << '\n'; return 1; } } while (false)

int main(int argc, char** argv) {
    using namespace embwave;
    Sampler sampler(500);
    Snapshot sample = sampler.sample(0);
    CHECK(!sample.elapsed_ns && sample.seq == 1);
    auto& task = sample.tasks.processes.at(0);
    task.name = std::string("A\"\\\n\0", 5) + "采集" + "\xff\xed\xa0\x80";
    task.exe_path = "/opt/路径/\"x\"\\\n\xff";
    sample.supports_paths = true;
    task.virt_bytes = std::numeric_limits<uint64_t>::max();
    if (task.uid) ++sample.tasks.diagnostics.uid_missing;
    task.uid.reset();
    // Distinct counts catch any transposition in the hand-written encoder.
    sample.tasks.diagnostics.vanished = 1;
    sample.tasks.diagnostics.denied = 2;
    sample.tasks.diagnostics.read_error = 3;
    sample.tasks.diagnostics.malformed = 4;
    sample.tasks.diagnostics.capped = 5;
    sample.tasks.diagnostics.duplicate = 6;
    sample.tasks.skipped = sample.tasks.diagnostics.skipped();
    sample.tasks.complete = false;
    sample.scheduler.backend = "tracefs";
    sample.scheduler.supported = true;
    sample.scheduler.lost_events = 2;
    sample.scheduler.parse_errors = 1;
    sample.scheduler.events_seen = 4;
    sample.scheduler.status = "采集测试";
    sample.scheduler.events.push_back({100, 250, 41, 42, 2, "worker", "running", "tracefs:sched_switch"});
    // Exercise both optional states even when the test kernel has no RAW clock.
    sample.monotonic_raw_ns.reset();
    CHECK(encode(sample, Format::JsonLines).find("\"monotonic_raw_ns\":null") != std::string::npos);
    const auto withoutRaw = encode(sample, Format::Protobuf);
    sample.monotonic_raw_ns = 5000000000ULL;
    const auto withRaw = encode(sample, Format::Protobuf);
    CHECK(withRaw.size() == withoutRaw.size() + 7); // two-byte tag plus five-byte varint
    CHECK(withRaw.compare(4, withoutRaw.size() - 4, withoutRaw, 4) == 0);
    CHECK(encode(sample, Format::JsonLines).find("\"monotonic_raw_ns\":5000000000") != std::string::npos);
    sample.monotonic_raw_ns.reset(); // Include an absent value in the three-frame decoder fixture.
    Filesystem denied;
    denied.error = "permission denied";
    denied.mountpoint = "/missing";
    sample.storage.filesystems = {denied};
    sample.storage.complete = false;
    const auto json = encode(sample, Format::JsonLines);
    CHECK(json.find('\n') == json.size()-1);
    CHECK(json.find("A\\\"\\\\\\u000a\\u0000采集\xef\xbf\xbd") != json.npos);
    CHECK(json.find("\"uid\":null") != json.npos);
    CHECK(json.find("\"supports_paths\":true") != json.npos);
    CHECK(json.find("\"skipped_processes\":21") != json.npos);
    CHECK(json.find("\"process_diagnostics\":{\"vanished\":1,\"denied\":2,\"read_error\":3,"
                    "\"malformed\":4,\"capped\":5,\"duplicate\":6,") != json.npos);
    CHECK(json.find("\"exe_path\":\"/opt/路径/\\\"x\\\"\\\\\\u000a\xef\xbf\xbd\"") != json.npos);
    CHECK(json.find("\"total_bytes\":null") != json.npos);
    CHECK(json.find("\"scheduler\":{\"backend\":\"tracefs\"") != json.npos);
    CHECK(json.find("\"lost_events\":2") != json.npos);
    CHECK(json.find("\"parse_errors\":1") != json.npos);
    CHECK(json.find("\"events_seen\":4") != json.npos);
    CHECK(json.find("\"start_ns\":100") != json.npos);
    CHECK(json.find("18446744073709551615") != json.npos);
    const auto binary = encode(sample, Format::Protobuf);
    CHECK(binary.size() > 6 && binary[4] == 8 && binary[5] == 1);
    uint32_t n = 0;
    for (int i = 0; i < 4; ++i) n = n * 256 + static_cast<unsigned char>(binary[i]);
    CHECK(n == binary.size() - 4);
    CHECK(binary.find("/opt/路径/\"x\"\\\n\xef\xbf\xbd") != binary.npos);
    task.exe_path = "";
    CHECK(encode(sample, Format::JsonLines).find("\"exe_path\":\"\"") != std::string::npos);
    task.exe_path.reset();
    CHECK(encode(sample, Format::JsonLines).find("\"exe_path\":null") != std::string::npos);
    // Optional pair for checking the exact same samples with a generated decoder.
    if (argc == 3) {
        std::ofstream pb(argv[1], std::ios::binary), lines(argv[2]);
        pb << binary;
        lines << json;
        for (int i = 0; i < 2; ++i) {
            const auto& next = sampler.sample(0);
            pb << encode(next, Format::Protobuf);
            lines << encode(next, Format::JsonLines);
        }
        CHECK(pb && lines);
    }
    return 0;
}
