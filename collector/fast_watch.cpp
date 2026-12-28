#include "fast_watch.h"
#include "sampler.h"
#include "watch.h"

#include <poll.h>
#include <sched.h>
#include <sys/eventfd.h>
#include <sys/timerfd.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <numeric>
#include <system_error>
#include <utility>

namespace embwave::watch {
namespace {

void notify(int fd) {
    // There are at most 65 outstanding tokens. Saturation cannot occur.
    while (eventfd_write(fd, 1)<0 && errno==EINTR) {}
}

// On supported little-endian Linux targets the scalar bit patterns below
// are already in wire order. Never transmit a compiler-padded C++ struct.
template<class T>
void append(std::string &bytes, T value) {
    static_assert(sizeof(T)==4 || sizeof(T)==8);
    bytes.append(reinterpret_cast<const char*>(&value),sizeof value);
}

// Coalesce adjacent or overlapping fields without reading padding or
// unrelated bytes. Offsets preserve the user-selected order in the output.
class Plan {
    struct Range {
        uint64_t address;
        unsigned offset, size;
    };
    std::vector<Range> ranges_;
    std::array<unsigned,8> offsets_{};
    std::array<char,64> bytes_{};
public:
    explicit Plan(const std::vector<FastField>& fields) {
        if (fields.empty() || fields.size()>offsets_.size())
            throw Error("command","无效的采样通道数");
        std::vector<unsigned> order(fields.size());
        std::iota(order.begin(),order.end(),0U);
        std::sort(order.begin(),order.end(),[&](unsigned a, unsigned b) {
            return fields[a].address<fields[b].address;
        });
        unsigned used=0;
        for (size_t i=0;i<fields.size();i++) {
            const auto index=order[i];
            const auto& field=fields[index];
            if (field.size==0 || field.size>8 || field.address>uint64_t(INT64_MAX)-field.size)
                throw Error("symbols","高速采样变量范围无效");
            if (ranges_.empty() || field.address>ranges_.back().address+ranges_.back().size)
                ranges_.push_back({field.address,used,0});
            auto& range=ranges_.back();
            const auto pos=unsigned(field.address-range.address);
            offsets_[index]=range.offset+pos;
            range.size=std::max(range.size,pos+field.size);
            used=range.offset+range.size;
        }
    }

    void read(int mem) {
        for (const auto& range : ranges_) {
            ssize_t n;
            do {
                n=pread(mem,bytes_.data()+range.offset,range.size,static_cast<off_t>(range.address));
            } while (n<0 && errno==EINTR);
            if (n==0) throw Error("identity","目标进程已退出或更换映像，采样已停止。");
            if (n!=static_cast<ssize_t>(range.size))
                throw Error("read","高速采样未能读取完整变量组，已停止本次观察。");
        }
    }

    void values(std::string& batch, const std::vector<FastField>& fields) const {
        for (size_t i=0;i<fields.size();i++) {
            uint64_t bits=0;
            std::memcpy(&bits,bytes_.data()+offsets_[i],fields[i].size);
            append(batch,bits);
        }
    }
};

void pin(int cpu) {
    if (cpu<0) return;
    cpu_set_t mask;
    if (cpu>=CPU_SETSIZE || sched_getaffinity(0,sizeof mask,&mask) || !CPU_ISSET(cpu,&mask))
        throw Error("affinity","采样 CPU 不在当前允许的核心范围内。请改用自动分配。");
    CPU_ZERO(&mask);
    CPU_SET(cpu,&mask);
    if (sched_setaffinity(0,sizeof mask,&mask))
        throw Error("affinity","无法绑定采样线程到指定 CPU。请改用自动分配。");
}

} // namespace

FastWatch::Descriptor::~Descriptor() { if (fd>=0) close(fd); }

FastWatch::FastWatch(int mem, const std::vector<FastField>& fields, uint32_t rev,
                     uint32_t periodUs, uint64_t count, int cpu)
    : ready_{eventfd(0,EFD_CLOEXEC|EFD_NONBLOCK|EFD_SEMAPHORE)},
      cancel_{eventfd(0,EFD_CLOEXEC|EFD_NONBLOCK)} {
    if (ready_.fd<0 || cancel_.fd<0) throw Error("fast","无法创建高速采样通知通道");
    try {
        worker_=std::thread([this,mem,fields,rev,periodUs,count,cpu] {
            try {
                produce(mem,fields,rev,periodUs,count,cpu);
            } catch (...) {
                std::lock_guard<std::mutex> lock(mutex_);
                error_=std::current_exception();
                notify(ready_.fd);
            }
        });
    } catch (const std::system_error &) {
        throw Error("fast","无法启动高速采样线程，请检查设备资源限制。");
    }
}

FastWatch::~FastWatch() {
    notify(cancel_.fd);
    worker_.join();
}

std::string FastWatch::next() {
    eventfd_t token;
    int result;
    do { result=eventfd_read(ready_.fd,&token); } while (result<0 && errno==EINTR);
    if (result<0 && errno==EAGAIN) return frame("{\"type\":\"idle\"}");
    if (result<0) throw Error("fast","高速采样通道异常");
    std::lock_guard<std::mutex> lock(mutex_);
    if (pending_.empty()) {
        if (error_) std::rethrow_exception(error_);
        throw Error("fast","高速采样批次状态异常");
    }
    auto bytes=std::move(pending_.front());
    pending_.pop_front();
    return bytes;
}

void FastWatch::produce(int mem, const std::vector<FastField>& fields,
                        uint32_t rev, uint32_t periodUs, uint64_t count, int cpu) {
    pin(cpu); // Applies to this thread only, never the target or launcher.
    const auto channels=uint32_t(fields.size());
    Plan plan(fields);
    // EWF1: magic, rev, period_us, width, rows, flags; each record:
    // seq (from 1), start_ns, span_ns, missed periods, 1..8 raw uint64s.
    // Flush within ~10 ms of sample time or after 256 rows, whichever first.
    const uint32_t limit=std::clamp(10000U/periodUs,1U,256U);
    std::string batch;
    batch.reserve(24+limit*(24+channels*8));
    uint32_t rows=0;
    uint64_t seq=0;
    Descriptor clock{timerfd_create(CLOCK_MONOTONIC,TFD_CLOEXEC)};
    const uint64_t interval=uint64_t(periodUs)*1000;
    auto ts=[](uint64_t ns) { return timespec{time_t(ns/1000000000),long(ns%1000000000)}; };
    const itimerspec spec{ts(interval),ts(monotonicNs()+interval)};
    if (clock.fd<0 || timerfd_settime(clock.fd,TFD_TIMER_ABSTIME,&spec,nullptr))
        throw Error("timer","设备无法启动高精度周期定时器。");
    pollfd events[]{{cancel_.fd,POLLIN,0},{clock.fd,POLLIN,0}};
    for (;;) {
        if (poll(events,2,-1)<0) {
            if (errno==EINTR) continue;
            throw Error("timer","等待设备定时器失败。");
        }
        if (events[0].revents) return;
        uint64_t elapsed=0;
        const ssize_t n=read(clock.fd,&elapsed,sizeof elapsed);
        if (n<0 && errno==EINTR) continue;
        if (n!=sizeof elapsed || !elapsed || elapsed-1>UINT32_MAX)
            throw Error("timer","无法读取定时器超期次数。");
        // One real sample per wakeup, never synthesize missed data.
        const uint64_t start=monotonicNs();
        plan.read(mem);
        const uint64_t span=monotonicNs()-start;
        if (span>UINT32_MAX) throw Error("overload","单组读取超时，高速采样已停止。");
        if (!rows) {
            batch.assign("EWF1",4);
            append(batch,rev);
            append(batch,periodUs);
            append(batch,channels);
            append(batch,uint32_t(0));
            append(batch,uint32_t(0));
        }
        append(batch,++seq);
        append(batch,start);
        append(batch,uint32_t(span));
        append(batch,uint32_t(elapsed-1));
        plan.values(batch,fields);
        const uint32_t final=seq==count ? 1 : 0;
        if (++rows<limit && !final) continue;
        std::memcpy(batch.data()+16,&rows,4);
        std::memcpy(batch.data()+20,&final,4);
        auto bytes=frame(batch);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (pending_.size()>=64)
                throw Error("overload","高速采样输出积压已达 64 批，已停止采样。请降低频率或通道数。");
            pending_.push_back(std::move(bytes));
        }
        notify(ready_.fd);
        if (final) return;
        rows=0;
    }
}

} // namespace embwave::watch
