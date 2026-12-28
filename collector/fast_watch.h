#pragma once

#include <cstdint>
#include <deque>
#include <exception>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace embwave::watch {

// Only Reader constructs fields, after checking the image, width and load
// bias. A client cannot send an address, a width or an arbitrary read plan.
struct FastField {
    uint64_t address;
    unsigned size;
};

// One producer per active FAST subscription. The existing session thread
// consumes whole batches; slow SSH clients never block the sampling thread.
class FastWatch {
public:
    FastWatch(int mem, const std::vector<FastField>& fields, uint32_t rev,
              uint32_t periodUs, uint64_t count, int cpu);
    ~FastWatch();
    FastWatch(const FastWatch&) = delete;
    FastWatch& operator=(const FastWatch&) = delete;
    int readyFd() const { return ready_.fd; }
    std::string next();
private:
    struct Descriptor {
        int fd;
        ~Descriptor();
    } ready_, cancel_;
    std::thread worker_;
    std::mutex mutex_;
    std::deque<std::string> pending_;
    std::exception_ptr error_;
    void produce(int mem, const std::vector<FastField>& fields, uint32_t rev,
                 uint32_t periodUs, uint64_t count, int cpu);
};
} // namespace embwave::watch
