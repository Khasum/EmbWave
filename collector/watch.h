#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <stdexcept>
#include <vector>

#include "watch_catalog.h"

namespace embwave::watch {

struct Error : std::runtime_error {
    const char *code;
    Error(const char *kind, const std::string &message) : std::runtime_error(message), code(kind) {}
};

std::string failure(const Error &err);
std::string frame(std::string_view body);

class FastWatch;

// One process image per channel. The peer can only subscribe to entries
// discovered locally in the main executable. Addresses never cross SSH.
class Reader {
public:
    Reader(int pid, std::string_view ticks, std::string_view boot);
    ~Reader();
    Reader(const Reader &) = delete;
    Reader &operator=(const Reader &) = delete;
    std::string catalogFrame() const;
    void select(std::string_view args, bool fast = false);
    std::string sample() const;
    uint64_t periodNs() const { return fast_ || selected_.empty() ? 500000000ULL : interval_ * 1000000ULL; }
    int readyFd() const;
    uint32_t revision() const { return rev_; }
private:
    struct File {
        int fd = -1;
        ~File();
    } proc_, mem_;
    uint64_t start_ = 0, bias_ = 0, phdr_ = 0;
    uint32_t rev_ = 0, interval_ = 100;
    Catalog catalog_;
    std::string metadata_;
    std::vector<size_t> selected_;
    // Destroy and join the producer before releasing the pinned address space.
    std::unique_ptr<FastWatch> fast_;
    void check() const;
};
} // namespace embwave::watch
