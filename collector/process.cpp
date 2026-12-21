#include "process.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <limits>
#include <memory>
#include <string_view>
#include <utility>

#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>

namespace embwave {
namespace {

template<typename T>
bool number(std::string_view text, T &value) {
    if (text.empty()) return false;
    const auto end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, value);
    return result.ec == std::errc{} && result.ptr == end;
}

std::string_view token(std::string_view &input) {
    constexpr auto space = " \t\n\r";
    const auto begin = input.find_first_not_of(space);
    if (begin == input.npos) return {};
    const auto end = input.find_first_of(space, begin);
    const auto field = input.substr(begin, end - begin);
    input.remove_prefix(std::min(end, input.size()));
    return field;
}

// stat embeds the literal comm, including spaces, newlines and ')' characters.
// The numeric suffix has no parentheses, so only the last ')' terminates it.
bool parseStat(std::string_view input, uint64_t page_size, Process &out) {
    const auto open = input.find(" (");
    const auto close = input.rfind(')');
    int pid;
    if (open == input.npos || close == input.npos || close < open + 2 ||
        !number(input.substr(0, open), pid) || pid != out.pid) return false;
    out.name.assign(input.substr(open + 2, close - open - 2));
    input.remove_prefix(close + 1);

    // Keep the kernel's 1-based field numbers. In particular, fields 16/17
    // are child CPU times and must not be included in this process's rate.
    std::array<std::string_view, 25> field;
    for (size_t i = 3; i < field.size(); ++i) field[i] = token(input);
    uint64_t user, system, pages;
    if (field[3].size() != 1 || !number(field[4], out.ppid) ||
        !number(field[14], user) || !number(field[15], system) ||
        !number(field[20], out.threads) || !number(field[22], out.start_ticks) ||
        !number(field[23], out.virt_bytes) || !number(field[24], pages)) return false;
    constexpr auto limit = std::numeric_limits<uint64_t>::max();
    if (limit - user < system || pages > limit / page_size) return false;
    out.state.assign(field[3]);
    out.cpu_ticks = user + system;
    out.rss_bytes = pages * page_size;
    return true;
}

std::optional<uint32_t> effectiveUid(std::string_view status) {
    while (!status.empty()) {
        const auto end = status.find('\n');
        auto line = status.substr(0, end);
        if (token(line) == "Uid:") {
            token(line); // real
            uint32_t uid;
            if (number(token(line), uid)) return uid;
            return std::nullopt;
        }
        if (end == status.npos) break;
        status.remove_prefix(end + 1);
    }
    return std::nullopt;
}

// A single page covers stat and the identity header of status. Do not read
// cmdline, environ, exe, or any process memory.
using Buffer = std::array<char, 4096>;
std::string_view readProc(int directory, const char *name, Buffer &buffer) {
    const int file = openat(directory, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (file < 0) return {};
    ssize_t count;
    do {
        count = read(file, buffer.data(), buffer.size());
    } while (count < 0 && errno == EINTR);
    close(file);
    if (count <= 0) return {};
    return {buffer.data(), static_cast<size_t>(count)};
}

bool readProcess(int root, const char *name, long page_size, Process &out) {
    // Resolve both files relative to one directory. A PID recycled during the
    // scan must not give an old stat record a different process's UID.
    const int dir = openat(root, name, O_DIRECTORY | O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (dir < 0) return false;
    Buffer buffer;
    const bool ok = parseStat(readProc(dir, "stat", buffer), page_size, out);
    if (ok) out.uid = effectiveUid(readProc(dir, "status", buffer));
    close(dir);
    return ok;
}

} // namespace

ProcessSampler::ProcessSampler(long hz, long page_size, std::string proc_root)
    : hz_(hz), page_size_(page_size), root_(std::move(proc_root)) {}

ProcessScan ProcessSampler::sample(uint64_t monotonic_ns) {
    ProcessScan scan;
    const auto closeDir = [](DIR *dir) { closedir(dir); };
    std::unique_ptr<DIR, decltype(closeDir)> root(opendir(root_.c_str()), closeDir);
    if (!root || hz_ <= 0 || page_size_ <= 0) {
        previous_.clear();
        return scan;
    }
    std::unordered_map<int, Counters> next;
    next.reserve(previous_.size());
    scan.processes.reserve(previous_.size());
    while (true) {
        errno = 0;
        const auto *entry = readdir(root.get());
        if (!entry) {
            // A working procfs must contain at least the collector itself.
            scan.complete = errno == 0 && !scan.skipped && !scan.processes.empty();
            break;
        }
        Process process;
        if (!number(entry->d_name, process.pid) || process.pid <= 0) continue;
        if (!readProcess(dirfd(root.get()), entry->d_name, page_size_, process)) {
            ++scan.skipped;
            continue;
        }
        const auto old = previous_.find(process.pid);
        if (old != previous_.end() && old->second.start_ticks == process.start_ticks &&
            process.cpu_ticks >= old->second.cpu_ticks && monotonic_ns > previous_ns_) {
            const double seconds = double(monotonic_ns - previous_ns_) / 1e9;
            process.cpu_pct = 100.0 * (process.cpu_ticks - old->second.cpu_ticks) / hz_ / seconds;
        }
        next.emplace(process.pid, Counters{process.start_ticks, process.cpu_ticks});
        scan.processes.push_back(std::move(process));
    }
    previous_ = std::move(next);
    previous_ns_ = monotonic_ns;
    std::sort(scan.processes.begin(), scan.processes.end(),
              [](const Process &a, const Process &b) { return a.pid < b.pid; });
    return scan;
}

} // namespace embwave
