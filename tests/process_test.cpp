#include "process.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

#include <sys/stat.h>
#include <unistd.h>

#define CHECK(condition) do { if (!(condition)) { \
    std::cerr << "process_test:" << __LINE__ << " failed: " #condition "\n"; return 1; \
} } while (false)

namespace {

struct Fixture {
    char path[64] = "/tmp/embwave-process-test-XXXXXX";
    std::string root;
    Fixture() {
        if (!mkdtemp(path)) throw std::runtime_error("mkdtemp failed");
        root = path;
    }
    ~Fixture() {
        for (const char *pid : {"/7", "/42", "/042", "/self"}) {
            unlink((root + pid + "/stat").c_str());
            unlink((root + pid + "/status").c_str());
            unlink((root + pid + "/exe").c_str());
            rmdir((root + pid).c_str());
        }
        rmdir(root.c_str());
    }
    bool write(const std::string &file, const std::string &text) const {
        std::ofstream stream(root + file);
        stream << text;
        stream.close();
        return bool(stream);
    }
};

std::string row(int pid, uint64_t ticks, uint64_t start = 4294967298ULL, int rss = 10) {
    return std::to_string(pid) + " (a b) (X)\ny)) S 2 3 4 0 -1 1 2 3 4 5 " +
           std::to_string(ticks) + " 10 999999 8000 20 -5 12 0 " +
           std::to_string(start) + " 5000000000 " + std::to_string(rss) + " 123\n";
}

} // namespace

int main() {
    Fixture fs;
    const auto empty = embwave::ProcessSampler(250, 65536, fs.root).sample(0);
    CHECK(!empty.complete && !empty.skipped && empty.diagnostics.scan_failed);
    CHECK(mkdir((fs.root + "/42").c_str(), 0700) == 0);
    CHECK(fs.write("/42/stat", row(42, 5000000000ULL)));
    CHECK(fs.write("/42/status", "Name:\tworker\nUid:\t1001\t2002\t1001\t1001\n"));
    // A dangling link is sufficient. The sampler must never open its target.
    const std::string binary = "/opt/lab tools/\"probe\"\n测试 (deleted)";
    const auto exe = fs.root + "/42/exe";
    CHECK(symlink(binary.c_str(), exe.c_str()) == 0);
    embwave::ProcessSampler sample(250, 65536, fs.root);
    auto first = sample.sample(0);
    CHECK(first.complete && first.skipped == 0 && first.processes.size() == 1);
    CHECK(!first.diagnostics.skipped() && !first.diagnostics.scan_failed &&
          !first.diagnostics.uid_missing && !first.diagnostics.path_missing);
    const auto &p = first.processes.front();
    CHECK(p.pid == 42 && p.ppid == 2 && p.name == "a b) (X)\ny)" && p.state == "S");
    CHECK(p.uid == 2002 && p.threads == 12 && !p.cpu_pct);
    CHECK(p.rss_bytes == 655360 && p.virt_bytes == 5000000000ULL);
    CHECK(p.start_ticks == 4294967298ULL && p.cpu_ticks == 5000000010ULL);
    CHECK(!p.exe_path);
    const embwave::PathTargets paths{{42, p.start_ticks}};

    // 250 ticks over 0.5 s at 250 Hz means two busy cores.
    CHECK(fs.write("/42/stat", row(42, 5000000250ULL)));
    auto second = sample.sample(500000000, paths);
    CHECK(second.complete && second.processes.front().cpu_pct == 200.0);
    CHECK(second.processes.front().exe_path == binary);
    CHECK(sample.sample(500000000).processes.at(0).cpu_pct == std::nullopt);
    CHECK(unlink(exe.c_str()) == 0);
    auto unavailable = sample.sample(1000000000, paths);
    CHECK(unavailable.complete && !unavailable.skipped && unavailable.processes.at(0).cpu_pct == 0.0);
    CHECK(unavailable.processes.at(0).exe_path && unavailable.processes.at(0).exe_path->empty());
    CHECK(unavailable.diagnostics.path_missing == 1);
    CHECK(symlink("/bin/new-worker", exe.c_str()) == 0);
    CHECK(fs.write("/42/stat", row(42, 5000000400ULL, 4294967299ULL)));
    auto reused = sample.sample(1500000000, paths);
    CHECK(reused.complete && !reused.processes.at(0).cpu_pct && !reused.processes.at(0).exe_path);
    CHECK(!reused.diagnostics.path_missing); // Unrequested paths are not missing metadata.
    CHECK(fs.write("/42/stat", row(42, 0, 4294967299ULL)));
    auto replacement = sample.sample(2000000000, {{42, 4294967299ULL}});
    CHECK(!replacement.processes.at(0).cpu_pct); // Decreasing counter.
    CHECK(replacement.processes.at(0).exe_path == "/bin/new-worker");
    CHECK(fs.write("/42/stat", row(42, 5, 4294967299ULL)));
    const auto rate = sample.sample(2600000000).processes.at(0).cpu_pct;
    CHECK(rate && std::abs(*rate - 100.0 / 30.0) < 1e-6);

    CHECK(mkdir((fs.root + "/7").c_str(), 0700) == 0);
    auto missing = sample.sample(3000000000);
    CHECK(!missing.complete && missing.skipped == 1 && missing.processes.size() == 1);
    CHECK(missing.diagnostics.vanished == 1 && !missing.diagnostics.scan_failed);
    CHECK(fs.write("/7/stat", ""));
    const auto eof = sample.sample(3100000000);
    CHECK(!eof.complete && eof.skipped == 1 && eof.diagnostics.read_error == 1);
    CHECK(fs.write("/7/stat", row(7, 20)));
    const auto childStat = fs.root + "/7/stat";
    CHECK(chmod(childStat.c_str(), 0000) == 0);
    // A privileged test runner may still be able to read this file.
    if (access(childStat.c_str(), R_OK) != 0) {
        const auto denied = sample.sample(3200000000);
        CHECK(!denied.complete && denied.skipped == 1 && denied.diagnostics.denied == 1);
    }
    CHECK(chmod(childStat.c_str(), 0600) == 0);
    auto partial = sample.sample(3500000000);
    CHECK(partial.complete && partial.processes.size() == 2);
    CHECK(!partial.skipped && partial.diagnostics.uid_missing == 1);
    CHECK(partial.processes.at(0).pid == 7 && !partial.processes.at(0).uid);
    CHECK(!partial.processes.at(0).cpu_pct && partial.processes.at(1).cpu_pct == 0.0);

    // Exercise the production cap with a small fixture. A partial table is
    // usable and an old row must never survive an in-place refresh.
    embwave::ProcessSampler capped(250, 65536, fs.root, 1);
    capped.sampleInto(partial, 1);
    CHECK(!partial.complete && partial.skipped == 1 && partial.processes.size() == 1);
    CHECK(partial.diagnostics.capped == 1 && !partial.diagnostics.vanished);
    capped.sampleInto(partial, 2);
    CHECK(partial.skipped == 1 && partial.processes.size() == 1);
    CHECK(partial.diagnostics.capped == 1 && partial.diagnostics.skipped() == partial.skipped);
    CHECK(partial.processes.at(0).cpu_pct == 0.0);

    // Self-monitoring requires only self/stat, even when other PIDs are present.
    embwave::ProcessSampler systemOnly(250, 65536, fs.root);
    CHECK(!systemOnly.sampleSelf(0));
    CHECK(mkdir((fs.root + "/self").c_str(), 0700) == 0);
    CHECK(fs.write("/self/stat", row(getpid(), 10)));
    const auto self = systemOnly.sampleSelf(1);
    CHECK(self && !self->cpu_pct && self->rss_bytes == 655360 && !self->uid);
    CHECK(fs.write("/self/stat", row(getpid(), 135)));
    const auto busy = systemOnly.sampleSelf(500000001);
    CHECK(busy && busy->cpu_pct == 100.0);
    CHECK(fs.write("/self/stat", "partial"));
    CHECK(!systemOnly.sampleSelf(1000000001));
    CHECK(fs.write("/self/stat", row(getpid(), 145)));
    const auto recovered = systemOnly.sampleSelf(1500000001);
    CHECK(recovered && !recovered->cpu_pct);
    CHECK(fs.write("/42/stat", "42 (partial) S 0"));
    const auto malformed = sample.sample(4000000000);
    CHECK(!malformed.complete && malformed.skipped == 1 && malformed.diagnostics.malformed == 1);
    CHECK(fs.write("/42/stat", row(42, 12, 4294967299ULL)));
    CHECK(!sample.sample(4500000000).processes.at(1).cpu_pct);
    CHECK(fs.write("/7/stat", row(8, 20))); // Wrong PID.
    CHECK(sample.sample(5000000000).skipped == 1);
    CHECK(fs.write("/7/stat", row(7, 20, 100, -1)));
    CHECK(sample.sample(5500000000).skipped == 1);
    auto invalid = row(7, 20);
    invalid.replace(invalid.find(" S 2 "), 5, " S -1 ");
    CHECK(fs.write("/7/stat", invalid));
    CHECK(sample.sample(6000000000).skipped == 1);
    invalid = row(7, 20);
    invalid.replace(invalid.find(" 12 0 "), 6, " 4294967296 0 ");
    CHECK(fs.write("/7/stat", invalid));
    CHECK(sample.sample(6500000000).skipped == 1);
    CHECK(fs.write("/7/stat", row(7, 20)));
    CHECK(mkdir((fs.root + "/042").c_str(), 0700) == 0);
    CHECK(fs.write("/042/stat", row(42, 30)));
    auto duplicate = sample.sample(7000000000);
    CHECK(!duplicate.complete && duplicate.skipped == 1 && duplicate.processes.size() == 2);
    CHECK(duplicate.diagnostics.duplicate == 1 && duplicate.diagnostics.skipped() == 1);
    CHECK(duplicate.diagnostics.uid_missing == static_cast<size_t>(std::count_if(
        duplicate.processes.begin(), duplicate.processes.end(), [](const auto &row) { return !row.uid; })));
    CHECK(duplicate.processes.at(0).pid == 7 && duplicate.processes.at(1).pid == 42);
    const auto absent = embwave::ProcessSampler(100, 4096, fs.root + "/absent").sample(1);
    CHECK(!absent.complete && absent.diagnostics.scan_failed && !absent.skipped);
    CHECK(!embwave::ProcessSampler(0, 4096, fs.root).sample(1).complete);
    CHECK(!embwave::ProcessSampler(100, 0, fs.root).sample(1).complete);

    // Check the actual procfs and effective identity on the target platform.
    embwave::ProcessSampler live(sysconf(_SC_CLK_TCK), sysconf(_SC_PAGESIZE));
    const auto scan = live.sample(1);
    const auto me = std::find_if(scan.processes.begin(), scan.processes.end(),
                                 [](const auto &proc) { return proc.pid == getpid(); });
    CHECK(me != scan.processes.end());
    CHECK(me->ppid == getppid() && me->uid == geteuid() && me->threads > 0);
    CHECK(!me->cpu_pct && !me->name.empty() && me->virt_bytes > 0);
    return 0;
}
