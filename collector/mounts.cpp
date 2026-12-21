#include "mounts.h"

#include <algorithm>
#include <cerrno>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <string_view>
#include <utility>

namespace embwave {
namespace {

bool decodePath(std::string_view path, std::string& result) {
    if (path.empty() || path.front() != '/') return false;
    for (size_t i = 0; i < path.size(); ++i) {
        if (path[i] != '\\') {
            result += path[i];
            continue;
        }
        const auto escape = path.substr(i, 4);
        if (escape == "\\040") result += ' ';
        else if (escape == "\\011") result += '\t';
        else if (escape == "\\012") result += '\n';
        else if (escape == "\\134") result += '\\';
        else return false;
        i += 3;
    }
    return true;
}

bool parseMount(const std::string& line, std::string& point, std::string& type) {
    std::istringstream row(line);
    std::string token, path;
    // mount ID, parent ID, major:minor, root, mount point, mount options
    if (!(row >> token >> token >> token >> token >> path >> token)) return false;
    while (row >> token && token != "-") {} // Variable number of optional fields.
    return (row >> type >> token >> token) && decodePath(path, point);
}

bool localStorage(std::string_view type) {
    // Unknown filesystems may be backed by a remote server or a userspace daemon.
    constexpr std::string_view local[] = {
        "ext2", "ext3", "ext4", "xfs", "btrfs", "f2fs", "vfat", "msdos", "exfat",
        "ntfs", "ntfs3", "zfs", "jfs", "bcachefs", "ubifs", "jffs2", "overlay"
    };
    return std::find(std::begin(local), std::end(local), type) != std::end(local);
}

bool blockedPath(const std::string& path, const std::set<std::string>& blocked) {
    if (blocked.count("/") || blocked.count(path)) return true;
    for (auto pos = path.find('/', 1); pos != std::string::npos; pos = path.find('/', pos + 1))
        if (blocked.count(path.substr(0, pos))) return true;
    return false;
}

void readCapacity(Filesystem& fs, detail::QueryCapacity query) {
    struct statvfs info {};
    if (query(fs.mountpoint.c_str(), &info) != 0) {
        const int code = errno;
        fs.error = "statvfs errno=" + std::to_string(code);
        return;
    }
    const uint64_t unit = info.f_frsize ? info.f_frsize : info.f_bsize;
    if (!unit || info.f_blocks > std::numeric_limits<uint64_t>::max() / unit ||
        info.f_bfree > info.f_blocks || info.f_bavail > info.f_bfree) {
        fs.error = "invalid statvfs counters";
        return;
    }
    fs.total_bytes = info.f_blocks * unit;
    fs.used_bytes = (info.f_blocks - info.f_bfree) * unit;
    // Reserved blocks are free, but not available to unprivileged writers.
    fs.available_bytes = info.f_bavail * unit;
    if (info.f_blocks)
        fs.used_pct = 100.0 * static_cast<double>(fs.used_bytes) / fs.total_bytes;
}

} // namespace

MountScan detail::readMounts(std::istream& mountinfo, QueryCapacity query) {
    MountScan result;
    std::map<std::string, std::string> candidates;
    std::set<std::string> blocked;
    std::string line;
    bool parsed = false;
    while (std::getline(mountinfo, line)) {
        std::string point, type;
        if (!parseMount(line, point, type)) {
            result.complete = false;
            continue;
        }
        parsed = true;
        const bool memory = type == "tmpfs" || type == "ramfs" || type == "rootfs";
        if (localStorage(type) || (point == "/" && (memory || type == "squashfs" || type == "erofs")))
            candidates[point] = type;
        else if (!memory && type != "devtmpfs")
            blocked.insert(point);
    }
    if (!parsed || !mountinfo.eof() || mountinfo.bad()) result.complete = false;
    // Inspect the entire table first. Looking up even a local child can traverse
    // an autofs or network parent, and an overmount can hide a local mount.
    for (const auto& [point, type] : candidates) {
        if (blockedPath(point, blocked)) continue;
        Filesystem fs;
        fs.mountpoint = point;
        fs.type = type;
        readCapacity(fs, query);
        if (!fs.error.empty()) result.complete = false;
        result.filesystems.push_back(std::move(fs));
    }
    return result;
}

MountScan scanMounts() {
    std::ifstream input("/proc/self/mountinfo");
    return detail::readMounts(input, ::statvfs);
}

} // namespace embwave
