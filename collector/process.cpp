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
    // An unusable identity or count must degrade this row to a partial scan,
    // not overflow a wire field and make the desktop reject the whole frame.
    if (out.ppid < 0 || out.threads > std::numeric_limits<int>::max() ||
        out.start_ticks > std::numeric_limits<int64_t>::max() ||
        limit - user < system || pages > limit / page_size) return false;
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

// Reuse one bounded buffer for stat, the identity header of status and the
// requested symlink text. Do not read cmdline, environ or process memory.
using Buffer = std::array<char, 4096>;
std::string_view readProc(int directory, const char *name, Buffer &buffer, int *error = nullptr) {
    const int file = openat(directory, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (file < 0) {
        if (error) *error = errno;
        return {};
    }
    ssize_t count;
    do {
        count = read(file, buffer.data(), buffer.size());
    } while (count < 0 && errno == EINTR);
    if (count < 0 && error) *error = errno; // close() may change errno
    close(file);
    if (count <= 0) return {};
    return {buffer.data(), static_cast<size_t>(count)};
}

// ENOENT is consistent with a process exiting during the scan, but can
// also result from procfs visibility restrictions. Do not infer an exit.
void readFailure(ProcessDiagnostics &d, int error) {
    if (error == ENOENT || error == ESRCH) ++d.vanished;
    else if (error == EACCES || error == EPERM) ++d.denied;
    else ++d.read_error;
}

bool readProcess(int root, const char *name, long page_size, const PathTargets &paths,
                 Process &out, ProcessDiagnostics &d) {
    // Resolve all entries relative to one procfs PID directory descriptor.
    // PID reuse cannot redirect the status or exe read to a different task.
    const int dir = openat(root, name, O_DIRECTORY | O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (dir < 0) {
        readFailure(d, errno);
        return false;
    }
    Buffer buffer;
    int error = 0;
    const auto stat = readProc(dir, "stat", buffer, &error);
    if (!parseStat(stat, page_size, out)) {
        if (stat.empty()) readFailure(d, error);
        else ++d.malformed;
        close(dir);
        return false;
    }
    out.uid = effectiveUid(readProc(dir, "status", buffer));
    if (paths.count({out.pid, out.start_ticks})) {
        // Only inspect the link. Never open the executable or publish a
        // truncated path. Denied access and kernel threads are normal.
        ssize_t length;
        do {
            length = readlinkat(dir, "exe", buffer.data(), buffer.size());
        } while (length < 0 && errno == EINTR);
        if (length > 0 && static_cast<size_t>(length) < buffer.size())
            out.exe_path.emplace(buffer.data(), static_cast<size_t>(length));
        else
            out.exe_path.emplace();
    }
    close(dir);
    return true;
}

} // namespace

ProcessSampler::ProcessSampler(long hz, long page_size, std::string proc_root, size_t limit)
    : hz_(hz), page_size_(page_size), root_(std::move(proc_root)),
      limit_(std::min(max_processes, limit)) {}

void ProcessSampler::updateRates(Process *rows, size_t count, uint64_t monotonic_ns) {
    // Both tables are in PID order. Merge in one pass, reusing the contiguous
    // counter array instead of allocating a fresh hash node per PID per tick.
    if (monotonic_ns > previous_ns_) {
        const double seconds = double(monotonic_ns - previous_ns_) / 1e9;
        auto old = previous_.begin();
        for (size_t i = 0; i < count && old != previous_.end(); ++i) {
            auto &p = rows[i];
            while (old != previous_.end() && old->pid < p.pid) ++old;
            if (old != previous_.end() && old->pid == p.pid && old->start_ticks == p.start_ticks &&
                p.cpu_ticks >= old->cpu_ticks)
                p.cpu_pct = 100.0 * (p.cpu_ticks - old->cpu_ticks) / hz_ / seconds;
        }
    }
    previous_.clear();
    previous_.reserve(count);
    for (size_t i = 0; i < count; ++i)
        previous_.push_back({rows[i].pid, rows[i].start_ticks, rows[i].cpu_ticks});
    previous_ns_ = monotonic_ns;
}

std::optional<Process> ProcessSampler::sampleSelf(uint64_t monotonic_ns) {
    Process self;
    self.pid = getpid();
    Buffer buffer;
    if (hz_ <= 0 || page_size_ <= 0 ||
        !parseStat(readProc(AT_FDCWD, (root_ + "/self/stat").c_str(), buffer), page_size_, self)) {
        previous_.clear();
        return std::nullopt;
    }
    updateRates(&self, 1, monotonic_ns);
    return self;
}

void ProcessSampler::sampleInto(ProcessScan &scan, uint64_t monotonic_ns, const PathTargets &paths) {
    auto &rows = scan.processes;
    rows.clear();
    scan.complete = false;
    scan.skipped = 0;
    auto &d = scan.diagnostics;
    d = {};
    const auto closeDir = [](DIR *dir) { closedir(dir); };
    std::unique_ptr<DIR, decltype(closeDir)> root(opendir(root_.c_str()), closeDir);
    if (!root || hz_ <= 0 || page_size_ <= 0) {
        d.scan_failed = true;
        previous_.clear();
        return;
    }
    rows.reserve(previous_.size());
    while (true) {
        errno = 0;
        const auto *entry = readdir(root.get());
        if (!entry) {
            // A working procfs must contain at least the collector itself.
            d.scan_failed = errno != 0 || (rows.empty() && !d.skipped());
            break;
        }
        Process process;
        if (!number(entry->d_name, process.pid) || process.pid <= 0) continue;
        if (rows.size() >= limit_) {
            ++d.capped;
            continue;
        }
        if (readProcess(dirfd(root.get()), entry->d_name, page_size_, paths, process, d))
            rows.push_back(std::move(process));
    }
    const auto byPid = [](const Process &a, const Process &b) { return a.pid < b.pid; };
    if (!std::is_sorted(rows.begin(), rows.end(), byPid))
        std::sort(rows.begin(), rows.end(), byPid);
    const auto end = std::unique(rows.begin(), rows.end(),
                                 [](const Process &a, const Process &b) { return a.pid == b.pid; });
    if (end != rows.end()) {
        d.duplicate = rows.end() - end;
        rows.erase(end, rows.end());
    }
    scan.skipped = d.skipped();
    scan.complete = !d.scan_failed && !scan.skipped;
    for (const auto &p : rows) {
        if (!p.uid) ++d.uid_missing;
        if (p.exe_path && p.exe_path->empty()) ++d.path_missing;
    }
    updateRates(rows.data(), rows.size(), monotonic_ns);
}

} // namespace embwave
