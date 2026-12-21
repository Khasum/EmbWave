#include "mounts.h"

#include <cerrno>
#include <iostream>
#include <limits>
#include <sstream>

#define CHECK(expr) do { if (!(expr)) { \
    std::cerr << "line " << __LINE__ << ": " << #expr << '\n'; return 1; \
} } while (false)

namespace {

std::vector<std::string> probes;

int query(const char* path, struct statvfs* stats) {
    const auto& point = probes.emplace_back(path);
    if (point == "/denied") {
        errno = EACCES;
        return -1;
    }
    stats->f_frsize = 1024;
    stats->f_bsize = 4096;
    stats->f_blocks = 100;
    stats->f_bfree = 25;
    stats->f_bavail = 20;
    if (point == "/fallback") stats->f_frsize = 0;
    if (point == "/overflow") stats->f_blocks = std::numeric_limits<uint64_t>::max();
    if (point == "/bad") stats->f_bfree = 101;
    if (point == "/zero") stats->f_blocks = stats->f_bfree = stats->f_bavail = 0;
    return 0;
}

embwave::MountScan replay(const std::string& input) {
    probes.clear();
    std::istringstream rows(input);
    return embwave::detail::readMounts(rows, query);
}

} // namespace

int main() {
    const auto local = replay(R"(27 22 8:1 / /data\040files\011a\012b\134040 rw shared:3 master:5 - ext4 /dev/sda1 rw
23 22 0:3 / / rw - overlay overlay rw,lowerdir=/a
25 22 0:4 / /proc rw - proc proc rw
26 22 0:5 / /dev rw - devtmpfs devtmpfs rw
28 22 0:6 / /run rw - tmpfs tmpfs rw
29 22 8:2 / /fallback rw - xfs /dev/sda2 rw
30 22 8:3 / /run/media rw - vfat /dev/sda3 rw
)");
    CHECK(local.complete && local.filesystems.size() == 4);
    const auto& root = local.filesystems.front();
    CHECK(root.mountpoint == "/" && root.type == "overlay");
    CHECK(root.total_bytes == 102400 && root.used_bytes == 76800);
    CHECK(root.available_bytes == 20480 && root.used_pct == 75);
    CHECK(root.error.empty());
    CHECK(local.filesystems[1].mountpoint == "/data files\ta\nb\\040");
    CHECK(local.filesystems[2].total_bytes == 409600);
    CHECK(local.filesystems[3].mountpoint == "/run/media");

    const auto remote = replay(R"(29 23 8:2 / /net/hidden rw - ext4 /dev/sda1 rw
23 22 0:3 / /net rw - autofs systemd-1 rw
24 22 0:4 / /net2 rw - ext4 /dev/sda2 rw
25 22 0:5 / /share rw - nfs4 server:/share rw
26 22 0:6 / /fuse rw - fuse.sshfs server:/other rw
27 22 0:7 / /other rw - cifs //server/folder rw
28 22 0:8 / /unknown rw - mystery nova rw
30 22 8:3 / /other rw - ext4 /dev/sda3 rw
)");
    CHECK(remote.complete && remote.filesystems.size() == 1);
    CHECK(probes.size() == 1 && probes[0] == "/net2");

    const auto failed = replay(R"(1 0 8:0 / /denied rw - ext4 /dev/sda rw
2 0 8:1 / /bad rw - ext4 /dev/sdb rw
3 0 8:2 / /overflow rw - ext4 /dev/sdc rw
4 0 8:3 / /zero rw - ext4 /dev/sdd rw
5 0 8:4 / /valid rw - ext4 /dev/sde rw
)");
    CHECK(!failed.complete && failed.filesystems.size() == 5);
    CHECK(!failed.filesystems[0].error.empty());
    CHECK(failed.filesystems[1].error == "statvfs errno=" + std::to_string(EACCES));
    CHECK(!failed.filesystems[2].error.empty() && !failed.filesystems[2].used_pct);
    CHECK(failed.filesystems[3].used_pct == 75);
    CHECK(failed.filesystems[4].error.empty() && !failed.filesystems[4].used_pct);
    CHECK(!replay("").complete);
    CHECK(!replay("truncated\n").complete);
    CHECK(!replay("1 0 8:0 / /oops\\000 rw - ext4 /dev/sda rw\n").complete);
    CHECK(probes.empty());
    return 0;
}
