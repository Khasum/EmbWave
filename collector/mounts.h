#pragma once

#include <cstdint>
#include <iosfwd>
#include <optional>
#include <string>
#include <sys/statvfs.h>
#include <vector>

namespace embwave {

struct Filesystem {
    std::string mountpoint, type;
    uint64_t total_bytes = 0, used_bytes = 0, available_bytes = 0;
    std::optional<double> used_pct;
    std::string error; // Nonempty when capacity fields are unavailable.
};

struct MountScan {
    bool complete = true;
    std::vector<Filesystem> filesystems;
};

MountScan scanMounts();

namespace detail {
// Replay mount tables and block accounting without mounting anything in tests.
using QueryCapacity = int (*)(const char*, struct statvfs*);
MountScan readMounts(std::istream& mountinfo, QueryCapacity query);
}

} // namespace embwave
