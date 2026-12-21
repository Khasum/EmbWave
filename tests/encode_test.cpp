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
    task.uid.reset();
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
    CHECK(json.find("\"exe_path\":\"/opt/路径/\\\"x\\\"\\\\\\u000a\xef\xbf\xbd\"") != json.npos);
    CHECK(json.find("\"total_bytes\":null") != json.npos);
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
