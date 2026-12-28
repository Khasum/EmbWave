#include "point.h"
#include "condition_capture.h"
#include "point_snapshot.h"
#include "sampler.h"
#include "spool_store.h"
#include "watch.h"

#if defined(__x86_64__) || defined(__aarch64__)
#include <asm/perf_regs.h>
#endif
#include <dirent.h>
#include <elf.h>
#include <fcntl.h>
#include <linux/hw_breakpoint.h>
#include <linux/perf_event.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <deque>
#include <condition_variable>
#include <limits>
#include <memory>
#include <mutex>
#include <random>
#include <thread>
#include <utility>
#include <vector>

namespace embwave::point {
namespace {
using watch::Error;
using std::to_string;
using std::string_view;
using std::string;

constexpr uint64_t leaseNs = 15000000000ULL;
constexpr uint64_t flushNs = 32000000ULL;
constexpr uint64_t idleNs = 500000000ULL;
constexpr size_t maxThreads = 8192;
constexpr unsigned stackBytes = 1024;
constexpr unsigned maxFields = 8;
constexpr unsigned maxPoints = 16;
constexpr unsigned ringLimit = 128*1024;

#if defined(__aarch64__)
constexpr unsigned spReg=PERF_REG_ARM64_SP;
bool gpr(int reg) {return reg>=PERF_REG_ARM64_X0 && reg<=PERF_REG_ARM64_SP;}
#elif defined(__x86_64__)
constexpr unsigned spReg=PERF_REG_X86_SP;
bool gpr(int reg) {
    return (reg>=PERF_REG_X86_AX && reg<=PERF_REG_X86_SP) ||
           (reg>=PERF_REG_X86_R8 && reg<=PERF_REG_X86_R15);
}
#else
constexpr unsigned spReg=0;
bool gpr(int) {return false;}
#endif

struct File {
    int fd;
    explicit File(int number=-1) : fd(number) {}
    File(const File&)=delete;
    File& operator=(const File&)=delete;
    ~File() { if (fd>=0) close(fd); }
};

[[noreturn]] void denied() {
    throw Error("permission","无权观察目标。仅支持同一账户且允许 Perf 调试的进程，请检查设备权限。");
}
[[noreturn]] void stale() {
    throw Error("identity","目标进程已退出、重启或更换映像，请重新选择进程。");
}
[[noreturn]] void threadGone() {
    throw Error("thread","所选线程已退出、实例变化或不属于此进程，请重新选择线程。");
}
[[noreturn]] void invalidOffset() {
    throw Error("offset","所选指令不在主程序的有效可执行加载段内，请刷新源码映射。");
}
[[noreturn]] void ioFailure(bool thread=false) {
    if (errno==EPERM || errno==EACCES) denied();
    if (thread) threadGone();
    stale();
}

uint64_t number(string_view v) {
    uint64_t out=0;
    const auto end=v.data()+v.size();
    const auto p=std::from_chars(v.data(),end,out);
    if (p.ec!=std::errc{} || p.ptr!=end) throw Error("command","采集点参数必须为十进制非负整数");
    return out;
}

struct Task {
    string start,name;
};
// Read proc records relative to the pinned directory, never by a supplied path.
// A task name may itself contain spaces, ')' or a newline.
Task taskInfo(int dir,bool thread) {
    File file(openat(dir,"stat",O_RDONLY|O_CLOEXEC));
    if (file.fd<0) ioFailure(thread);
    char buffer[4096];
    const auto n=read(file.fd,buffer,sizeof(buffer));
    if (n<0) ioFailure(thread);
    string_view s(buffer,size_t(n));
    const auto begin=s.find('('), end=s.rfind(')');
    if (begin==s.npos || end==s.npos || end<=begin || s.size()-end<4 ||
        s[end+2]=='Z' || s[end+2]=='X') {
        if (thread) threadGone();
        stale();
    }
    // Check actual IDs rather than directory ownership. procfs may report
    // uid 0 for non-dumpable tasks or for a directory left by a dead task.
    File status(openat(dir,"status",O_RDONLY|O_CLOEXEC));
    if (status.fd<0) ioFailure(thread);
    char info[1024];
    const auto count=read(status.fd,info,sizeof(info)-1);
    if (count<0) ioFailure(thread);
    if (!count && thread) threadGone();
    if (!count) stale();
    info[count]='\0';
    const auto *uid=std::strstr(info,"\nUid:");
    unsigned real,effective,saved,fs;
    if (!uid || sscanf(uid," Uid: %u %u %u %u",&real,&effective,&saved,&fs)!=4 ||
        real!=geteuid() || effective!=real || saved!=real || fs!=real) denied();
    const auto name=s.substr(begin+1,end-begin-1);
    s.remove_prefix(end+2);
    for (int field=3;field<22;++field) {
        const auto p=s.find(' ');
        if (p==s.npos) stale();
        s.remove_prefix(p+1);
    }
    return {string(s.substr(0,s.find(' '))),string(name)};
}

struct Target {
    int pid;
    string ticks,boot,build;
    File proc,exe,maps;
    struct stat identity{};
    uint16_t machine=0;

    Target(int id,string_view start,string_view bootId) : pid(id),ticks(start),boot(bootId) {
        File host(open("/proc/sys/kernel/random/boot_id",O_RDONLY|O_CLOEXEC));
        char data[64];
        if (bootId.size()!=36 || read(host.fd,data,sizeof(data))!=37 || string_view(data,36)!=bootId)
            stale();
        if (getuid()!=geteuid() || getgid()!=getegid()) denied();
        proc.fd=open(("/proc/"+to_string(pid)).c_str(),O_DIRECTORY|O_RDONLY|O_CLOEXEC);
        if (proc.fd<0) ioFailure();
        if (taskInfo(proc.fd,false).start!=ticks) stale();
        exe.fd=openat(proc.fd,"exe",O_RDONLY|O_CLOEXEC);
        if (exe.fd<0 || fstat(exe.fd,&identity)) ioFailure();
        // maps holds a reference to the original mm. An exec of even the same
        // image leaves that mm without users and invalidates a fresh traversal.
        maps.fd=openat(proc.fd,"maps",O_RDONLY|O_CLOEXEC);
        if (maps.fd<0) ioFailure();
        try {
            const auto elf=watch::identifyElf(exe.fd);
            machine=elf.machine;
            build=elf.buildId;
        } catch (const std::runtime_error &e) {
            throw Error("build",e.what());
        }
        if (build.empty()) throw Error("build","主程序缺少 Build ID，无法确认采集点映像");
#if defined(__aarch64__)
        if (machine!=EM_AARCH64) throw Error("unsupported","此采集器只支持 ARM64 主程序");
#elif defined(__x86_64__)
        if (machine!=EM_X86_64) throw Error("unsupported","此采集器只支持 x86_64 主程序");
#else
        throw Error("unsupported","硬件执行断点只支持 ARM64 或 x86_64 设备");
#endif
        check();
    }
    void check() const {
        if (taskInfo(proc.fd,false).start!=ticks) stale();
        struct stat st{};
        if (fstatat(proc.fd,"exe",&st,0)) ioFailure();
        char c;
        if (st.st_ino!=identity.st_ino || st.st_dev!=identity.st_dev || st.st_size!=identity.st_size ||
            st.st_ctim.tv_sec!=identity.st_ctim.tv_sec || st.st_ctim.tv_nsec!=identity.st_ctim.tv_nsec ||
            pread(maps.fd,&c,1,0)!=1) stale();
    }
    int openThread(int tid) const {
        return openat(proc.fd,("task/"+to_string(tid)).c_str(),O_DIRECTORY|O_RDONLY|O_CLOEXEC);
    }
    string list() const {
        check();
        const int fd=openat(proc.fd,"task",O_DIRECTORY|O_RDONLY|O_CLOEXEC);
        if (fd<0) ioFailure();
        std::unique_ptr<DIR,int(*)(DIR*)> tasks(fdopendir(fd),closedir);
        if (!tasks) {close(fd); stale();}
        std::vector<int> tids;
        for (;;) {
            errno=0;
            const auto *ent=readdir(tasks.get());
            if (!ent) {
                if (errno) ioFailure();
                break;
            }
            if (ent->d_name[0]=='.') continue;
            if (tids.size()>=maxThreads) throw Error("overload","目标线程数超过 8192，无法安全列举");
            const auto tid=number(ent->d_name);
            if (tid && tid<=INT32_MAX) tids.push_back(int(tid));
        }
        std::sort(tids.begin(),tids.end());
        string s="{\"type\":\"threads\",\"buildId\":"+jsonString(build)+",\"threads\":[";
        for (const int tid:tids) {
            File thread(openThread(tid));
            if (thread.fd<0) {
                if (errno==ENOENT || errno==ESRCH) continue;
                ioFailure(true);
            }
            try {
                const auto t=taskInfo(thread.fd,true);
                if (s.back()!='[') s+=',';
                s+="{\"tid\":"+to_string(tid)+",\"start\":"+jsonString(t.start)+",\"name\":"+jsonString(t.name)+"}";
            } catch (const Error &e) {
                if (string_view(e.code)!="thread") throw;
            }
        }
        check();
        return s+"]}";
    }

    uint64_t address(uint64_t offset) const {
        // A file offset is not a virtual address. Require a matching executable
        // PT_LOAD and the precise, mapped device/inode and file range.
        Elf64_Ehdr e{};
        if (pread(exe.fd,&e,sizeof(e),0)!=sizeof(e) || !e.e_phnum || e.e_phnum>1024 ||
            e.e_phentsize!=sizeof(Elf64_Phdr) || e.e_phoff>uint64_t(identity.st_size) ||
            offset>=uint64_t(identity.st_size)) invalidOffset();
        const size_t bytes=e.e_phnum*sizeof(Elf64_Phdr);
        std::vector<Elf64_Phdr> ph(e.e_phnum);
        if (pread(exe.fd,ph.data(),bytes,off_t(e.e_phoff))!=ssize_t(bytes)) invalidOffset();
        const unsigned width=machine==EM_AARCH64 ? 4 : 1;
        if (offset%width || !std::any_of(ph.begin(),ph.end(),[&](const Elf64_Phdr &h){
            return h.p_type==PT_LOAD && (h.p_flags&PF_X) && offset>=h.p_offset &&
                   h.p_filesz>=width && offset-h.p_offset<=h.p_filesz-width &&
                   h.p_offset<=uint64_t(identity.st_size) && h.p_filesz<=uint64_t(identity.st_size)-h.p_offset;
        })) invalidOffset();

        // Use a separate traversal so the mm identity check retains its own fd.
        const int fd=openat(proc.fd,"maps",O_RDONLY|O_CLOEXEC);
        if (fd<0) ioFailure();
        std::unique_ptr<FILE,int(*)(FILE*)> stream(fdopen(fd,"r"),fclose);
        if (!stream) {close(fd);stale();}
        char line[8192];
        uint64_t pc=0;
        size_t bytesRead=0;
        while (fgets(line,sizeof(line),stream.get())) {
            bytesRead+=std::strlen(line);
            if (bytesRead>16*1024*1024 || !std::strchr(line,'\n')) invalidOffset();
            unsigned long long begin,end,off,ino;
            unsigned maj,min;
            char flags[5]{};
            if (sscanf(line,"%llx-%llx %4s %llx %x:%x %llu",&begin,&end,flags,&off,&maj,&min,&ino)!=7 ||
                flags[2]!='x' || ino!=identity.st_ino || makedev(maj,min)!=identity.st_dev ||
                offset<off || end<=begin || end-begin<width || offset-off>end-begin-width) continue;
            if (pc) throw Error("offset","主程序包含多个匹配的可执行映射，无法唯一定位采集点");
            pc=begin+(offset-off);
        }
        if (!pc || pc%width || ferror(stream.get())) invalidOffset();
        return pc;
    }
};

// Bound pending output and the time any armed probe can spend waiting
// for a slow/abandoned consumer. poll() still services STOP and DISARM.
class Channel {
    int flags_=fcntl(STDOUT_FILENO,F_GETFL);
    std::deque<string> queue_;
    size_t bytes_=0,offset_=0;
    uint64_t blockedAt_=0;
public:
    Channel() {
        if (flags_<0 || fcntl(STDOUT_FILENO,F_SETFL,flags_|O_NONBLOCK)<0)
            throw std::runtime_error("cannot initialize point stdout");
    }
    ~Channel() {fcntl(STDOUT_FILENO,F_SETFL,flags_);}
    bool pending() const {return !queue_.empty();}
    void enqueue(string frame) {
        if (!pending()) blockedAt_=monotonicNs();
        bytes_+=frame.size();
        queue_.push_back(std::move(frame));
    }
    void send(string_view body) {
        if (bytes_+body.size()>1024*1024)
            throw Error("overload","采集点输出积压，已卸载断点。请增大抽样间隔。");
        enqueue(watch::frame(body));
    }
    bool flush() {
        while (pending()) {
            const auto &s=queue_.front();
            auto n=write(STDOUT_FILENO,s.data()+offset_,s.size()-offset_);
            if (n<0 && errno==EINTR) return true;
            if (n<0 && (errno==EAGAIN || errno==EWOULDBLOCK)) return true;
            if (n<=0) return false;
            bytes_-=n;
            offset_+=n;
            if (offset_==s.size()) {
                offset_=0;
                queue_.pop_front();
                blockedAt_=monotonicNs();
            }
        }
        return true;
    }
    void check(uint64_t now) const {
        if (pending() && now-blockedAt_>2000000000ULL)
            throw Error("overload","采集点输出阻塞，已卸载断点。请检查链路或增大抽样间隔。");
    }
};

// Condition segments are emitted on the normal collector path, but disk I/O
// must never run in that path.  This single-writer queue keeps the Perf ring
// drain bounded while the worker performs the durable sidecar update.
class SpoolWriter {
    struct Pending {
        uint64_t timestampNs=0;
        string payload;
    };
    static constexpr size_t maxPending=64;
    static constexpr size_t maxPendingBytes=8*1024*1024;
    spool::SpoolStore store_;
    mutable std::mutex mutex_;
    mutable std::condition_variable ready_;
    std::deque<Pending> pending_;
    size_t pendingBytes_=0;
    std::thread worker_;
    bool stop_=false;
    bool busy_=false;
    uint64_t enqueued_=0;
    uint64_t written_=0;
    uint64_t dropped_=0;
    uint64_t queueDropped_=0;
    uint64_t writeFailed_=0;
    string error_;

    void run() {
        for (;;) {
            Pending item;
            {
                std::unique_lock lock(mutex_);
                ready_.wait(lock,[&]{return stop_ || !pending_.empty();});
                if (pending_.empty() && stop_) break;
                item=std::move(pending_.front());
                pending_.pop_front();
                pendingBytes_-=item.payload.size();
                busy_=true;
            }
            string error;
            const bool ok=store_.append(item.timestampNs,item.payload,&error);
            {
                std::lock_guard lock(mutex_);
                if (!ok) {
                    ++dropped_;
                    ++writeFailed_;
                    if (error_.empty()) error_=std::move(error);
                } else ++written_;
                busy_=false;
                ready_.notify_all();
            }
        }
        ready_.notify_all();
    }

    bool idle(string *error) const {
        std::lock_guard lock(mutex_);
        // The Session loop also drains Perf rings. Waiting here would stop
        // that drain while fdatasync is in progress and can turn a history
        // request into a real-time ring overflow. Control commands therefore
        // fail fast and can be retried after pending reaches zero.
        if (!pending_.empty() || busy_) {
            if (error) *error="条件 spool 正在后台落盘，请稍后重试";
            return false;
        }
        if (error && !error_.empty()) *error=error_;
        return true;
    }

public:
    explicit SpoolWriter(const spool::Config &config) {
        string error;
        if (!store_.open(config,&error))
            throw std::runtime_error(error.empty()?"无法打开条件 spool":error);
        worker_=std::thread([this]{run();});
    }
    ~SpoolWriter() {
        {
            std::lock_guard lock(mutex_);
            stop_=true;
            ready_.notify_all();
        }
        if (worker_.joinable()) worker_.join();
    }
    SpoolWriter(const SpoolWriter&)=delete;
    SpoolWriter& operator=(const SpoolWriter&)=delete;

    bool enqueue(uint64_t timestampNs,string payload) {
        std::lock_guard lock(mutex_);
        if (stop_ || !error_.empty()) {
            ++dropped_;
            return false;
        }
        if (pending_.size()>=maxPending || payload.size()>maxPendingBytes-
            std::min(pendingBytes_,maxPendingBytes)) {
            ++dropped_;
            ++queueDropped_;
            if (error_.empty()) error_="条件 spool 写入队列已满";
            return false;
        }
        pendingBytes_+=payload.size();
        pending_.push_back({timestampNs,std::move(payload)});
        ++enqueued_;
        ready_.notify_one();
        return true;
    }
    bool list(std::vector<spool::Record> &records,string *error) const {
        if (!idle(error)) return false;
        std::lock_guard lock(mutex_);
        return store_.list(records,error);
    }
    bool read(uint64_t afterOrdinal,size_t limit,size_t maxBytes,
              spool::Page &page,string *error) const {
        if (!idle(error)) return false;
        std::lock_guard lock(mutex_);
        return store_.read(afterOrdinal,limit,maxBytes,page,error);
    }
    bool clear(string *error) {
        if (!idle(error)) return false;
        std::lock_guard lock(mutex_);
        return store_.clear(error);
    }
    struct Stats {
        uint64_t enqueued=0,written=0,dropped=0,queueDropped=0,writeFailed=0;
        size_t pending=0,pendingBytes=0;
        string error;
    };
    Stats stats() const {
        std::lock_guard lock(mutex_);
        return {enqueued_,written_,dropped_,queueDropped_,writeFailed_,
                pending_.size(),pendingBytes_,error_};
    }
};

void sendCondition(Channel &out,SpoolWriter *spool,const ConditionSegment &segment) {
    const auto payload=encodeConditionSegment(segment);
    out.send(payload);
    if (spool) spool->enqueue(segment.lastNs?segment.lastNs:monotonicNs(),payload);
}

[[noreturn]] void perfFailure() {
    switch(errno) {
    case EPERM: case EACCES: denied();
    case ESRCH: threadGone();
    case EBUSY: case ENOSPC:
        throw Error("slots","设备执行断点资源不足或已被其他调试器占用");
    case ENODEV: case ENOSYS: case EOPNOTSUPP: case ENOENT: case EINVAL:
        throw Error("unsupported","设备或当前内核不支持 Perf 硬件执行断点采集");
    case ENOMEM:
        throw Error("perf","无法分配 Perf 事件缓冲区，请检查设备资源和锁定内存限额");
    default: throw Error("perf","Perf 执行断点操作失败，errno="+to_string(errno));
    }
}
[[noreturn]] void invalidRecord() {
    throw Error("perf","Perf 事件异常或与所选采集点不一致，采集已停止");
}

struct Mapping {
    perf_event_mmap_page *meta=nullptr;
    size_t bytes=0;
    ~Mapping() {if (meta) munmap(meta,bytes);}
    void setup(int fd,unsigned budget) {
        const long page=sysconf(_SC_PAGESIZE);
        if (page<=0 || page>65536) throw Error("unsupported","不支持的设备页大小");
        bytes=(1+std::max<size_t>(1,budget/size_t(page)))*size_t(page);
        void *p=mmap(nullptr,bytes,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
        if (p==MAP_FAILED && (errno==ENOMEM || errno==EPERM || errno==EACCES))
            throw Error("memlock","无法映射 Perf 缓冲区，请检查锁定内存额度或减少采集点。");
        if (p==MAP_FAILED) perfFailure();
        meta=static_cast<perf_event_mmap_page*>(p);
        if (!meta->data_size || meta->data_offset>bytes || meta->data_size>bytes-meta->data_offset)
            invalidRecord();
    }
};

struct Event {
    perf_event_header header;
    uint64_t pc;
    uint32_t pid,tid;
    uint64_t ns;
    uint32_t cpu,reserved;
};
static_assert(sizeof(Event)==40);

// A record may wrap anywhere, including in a register or an individual scalar.
// Only advance within the current record, never into adjacent event data.
struct Record {
    const unsigned char *ring;
    uint64_t size,at,left;

    void copy(void *dst,uint64_t bytes,uint64_t skip=0) const {
        if (skip>left || bytes>left-skip) invalidRecord();
        const auto off=(at+skip)%size,part=std::min(bytes,size-off);
        std::memcpy(dst,ring+off,part);
        if (part<bytes) std::memcpy(static_cast<unsigned char*>(dst)+part,ring,bytes-part);
    }
    void advance(uint64_t bytes) {
        if (bytes>left) invalidRecord();
        at+=bytes;
        left-=bytes;
    }
    template<typename T> T take() {
        T item;
        copy(&item,sizeof(item));
        advance(sizeof(item));
        return item;
    }
};

bool supported(const Field &field) {
    if (!field.reason.empty() || !gpr(field.reg)) return false;
    if (field.kind=='f') return field.bytes==4 || field.bytes==8;
    if (field.kind!='i' && field.kind!='u' && field.kind!='b') return false;
    return field.bytes==1 || field.bytes==2 || field.bytes==4 || field.bytes==8;
}

// Numeric strings preserve integer precision in JSON clients. An invalid field
// occupies its own slot, so it cannot shift or invalidate its neighbours.
string scalar(const Field &field,uint64_t raw) {
    if (field.bytes<8) raw&=(uint64_t(1)<<(8*field.bytes))-1;
    if (field.kind=='b') return raw ? "\"1\"" : "\"0\"";
    if (field.kind=='f') {
        double value;
        if (field.bytes==4) {
            float f;
            std::memcpy(&f,&raw,sizeof(f));
            value=f;
        } else std::memcpy(&value,&raw,sizeof(value));
        if (!std::isfinite(value)) return "null";
        char text[48];
        const int digits=field.bytes==4?std::numeric_limits<float>::max_digits10:
                                        std::numeric_limits<double>::max_digits10;
        std::snprintf(text,sizeof(text),"%.*g",digits,value);
        return jsonString(text);
    }
    const auto sign=uint64_t(1)<<(8*field.bytes-1);
    if (field.kind=='i' && (raw&sign)) return "\"-"+to_string(sign-(raw^sign))+"\"";
    return "\""+to_string(raw)+"\"";
}

std::optional<double> numeric(const Field &field,uint64_t raw) {
    if (field.bytes<8) raw&=(uint64_t(1)<<(8*field.bytes))-1;
    if (field.kind=='b') return raw?1.0:0.0;
    if (field.kind=='f') {
        double value;
        if (field.bytes==4) {
            float f;
            std::memcpy(&f,&raw,sizeof(f));
            value=f;
        } else std::memcpy(&value,&raw,sizeof(value));
        return std::isfinite(value)?std::optional<double>(value):std::nullopt;
    }
    if (field.kind=='i') {
        const auto sign=uint64_t(1)<<(8*field.bytes-1);
        if (raw&sign)
            return -static_cast<double>(sign-(raw^sign));
        return static_cast<double>(raw);
    }
    if (field.kind=='u') return static_cast<double>(raw);
    return std::nullopt;
}

struct Selection {
    std::vector<unsigned> ids;
    std::vector<Field> fields;
    uint64_t mask=0;
    bool stack=false;

    void select(const Catalogue &catalogue,string_view list) {
        for (;;) {
            const auto end=list.find(',');
            const auto id=number(list.substr(0,end));
            if (id>=catalogue.fields.size() || !supported(catalogue.fields[id]))
                throw Error("locals","局部变量不存在或无法在此指令求值，请刷新目录后重选。");
            if (ids.size()>=maxFields) throw Error("locals","一次最多采集 8 个局部变量。");
            if (std::find(ids.begin(),ids.end(),id)!=ids.end())
                throw Error("locals","重复选择了同一个局部变量。");
            ids.push_back(unsigned(id));
            const auto &f=catalogue.fields[id];
            fields.push_back(f);
            mask|=uint64_t(1)<<f.reg;
            if (f.stack) {stack=true;mask|=uint64_t(1)<<spReg;}
            if (end==list.npos) return;
            list.remove_prefix(end+1);
        }
    }

    string confirmed() const {
        if (ids.empty()) return {};
        string s=",\"ids\":[";
        for (unsigned id:ids) {
            if (s.back()!='[') s+=',';
            s+=to_string(id);
        }
        return s+']';
    }

    // Resolve every field exclusively from this breakpoint's perf sample.
    // No memory read after resuming the thread and no raw context on the wire.
    void append(string &row,Record record,
                std::vector<std::optional<double>> *values=nullptr) const {
        if (values) values->clear();
        if (!mask) {
            if (record.left) invalidRecord();
            return;
        }
        const auto abi=record.take<uint64_t>();
        if (abi!=PERF_SAMPLE_REGS_ABI_NONE && abi!=PERF_SAMPLE_REGS_ABI_64) invalidRecord();
        uint64_t regs[64]{};
        if (abi==PERF_SAMPLE_REGS_ABI_64) {
            for (unsigned i=0;i<64;++i)
                if (mask&(uint64_t(1)<<i)) regs[i]=record.take<uint64_t>();
        }
        auto bytes=record;
        bytes.left=0;
        if (stack) {
            const auto size=record.take<uint64_t>();
            if (size>stackBytes) invalidRecord();
            if (size) {
                bytes=record;
                record.advance(size);
                bytes.left=record.take<uint64_t>(); // dyn_size, excluding unreadable padding
                if (bytes.left>size) invalidRecord();
            }
        }
        if (record.left) invalidRecord();
        row+=",[";
        for (const auto &f:fields) {
            if (row.back()!='[') row+=',';
            if (abi==PERF_SAMPLE_REGS_ABI_NONE) {
                row+="null";
                if (values) values->push_back(std::nullopt);
                continue;
            }
            uint64_t raw=regs[f.reg];
            if (f.stack) {
                const auto sp=regs[spReg],address=raw+uint64_t(f.offset);
                if (!sp || (f.offset<0?address>raw:address<raw) || address<sp ||
                    f.bytes>bytes.left || address-sp>bytes.left-f.bytes) {
                    row+="null";
                    if (values) values->push_back(std::nullopt);
                    continue;
                }
                raw=0;
                bytes.copy(&raw,f.bytes,address-sp);
            }
            row+=scalar(f,raw);
            if (values) values->push_back(numeric(f,raw));
        }
        row+=']';
    }
};

perf_event_attr breakpoint(const Target &target,uint64_t pc) {
    perf_event_attr a{};
    a.size=sizeof(a);
    a.type=PERF_TYPE_BREAKPOINT;
    a.bp_type=HW_BREAKPOINT_X;
    a.bp_len=target.machine==EM_AARCH64?HW_BREAKPOINT_LEN_4:HW_BREAKPOINT_LEN_8;
    a.bp_addr=pc;
    a.pinned=1;
    a.disabled=1;
    a.exclude_kernel=1;
    a.exclude_hv=1;
    return a;
}

// Disabled, pinned perf events reserve execution slots without triggering
// the instruction. Release every descriptor before reporting the result.
unsigned availableSlots(const Target &target,int tid,string_view start,uint64_t offset) {
    target.check();
    File thread(target.openThread(tid));
    if (thread.fd<0) ioFailure(true);
    if (taskInfo(thread.fd,true).start!=start) threadGone();
    auto attr=breakpoint(target,target.address(offset));
    std::array<File,maxPoints> probes;
    unsigned n=0;
    for (;n<probes.size();++n) {
        probes[n].fd=int(syscall(__NR_perf_event_open,&attr,tid,-1,-1,PERF_FLAG_FD_CLOEXEC));
        if (probes[n].fd<0) {
            if (errno==ENOSPC || errno==EBUSY) break;
            perfFailure();
        }
    }
    target.check();
    if (taskInfo(thread.fd,true).start!=start) threadGone();
    return n;
}

struct Config {
    string tag;
    int tid;
    string start;
    uint64_t offset,every;
    Selection selection;
};

class Point {
    const Target &target_;
    int tid_;
    string start_,tag_,suffix_;
    File thread_,event_;
    Mapping ring_;
    Selection selection_;
    std::unique_ptr<ConditionCapture> condition_;
    std::vector<std::optional<double>> conditionValues_;
    uint64_t offset_,pc_,every_,tail_=0,lastTime_=0,hits_=0,samples_=0,lost_=0,throttle_=0;
    uint64_t nextReport_=0;
    bool armed_=false;

    SpoolWriter *spool_=nullptr;

    void check() const {
        target_.check();
        if (taskInfo(thread_.fd,true).start!=start_) threadGone();
    }
    void readCount() {
        struct {uint64_t hits,enabled,running;} c{};
        const auto n=read(event_.fd,&c,sizeof(c));
        if (n<0) perfFailure();
        if (n==0 || c.enabled!=c.running)
            throw Error("slots","执行断点未能持续运行，请检查设备断点资源");
        if (n!=sizeof(c) || c.hits<hits_) invalidRecord();
        hits_=c.hits;
    }
    string totals() const {
        return suffix_+",\"hits\":\""+to_string(hits_)+"\",\"lost\":\""+to_string(lost_)+
            "\",\"throttle\":\""+to_string(throttle_)+"\"";
    }
    void batch(Channel &out,const string &rows) {
        out.send("{\"type\":\"events\""+totals()+",\"events\":["+rows+"]}");
        nextReport_=monotonicNs()+idleNs;
    }
public:
    Point(const Target &target,const Config &cfg,unsigned budget,SpoolWriter *spool)
        : target_(target),tid_(cfg.tid),start_(cfg.start),tag_(cfg.tag),
          suffix_(cfg.tag.empty()?"":",\"tag\":"+jsonString(cfg.tag)),
          selection_(cfg.selection),offset_(cfg.offset),pc_(target.address(offset_)),every_(cfg.every),
          spool_(spool) {
        thread_.fd=target.openThread(tid_);
        if (thread_.fd<0) ioFailure(true);
        check();
        auto a=breakpoint(target_,pc_);
        a.comm=1;
        a.comm_exec=1;
        a.read_format=PERF_FORMAT_TOTAL_TIME_ENABLED|PERF_FORMAT_TOTAL_TIME_RUNNING;
        a.sample_period=every_;
        // Do not request PERF_SAMPLE_PERIOD, which can alter
        // every-N semantics on the software-event path in older kernels.
        a.sample_type=PERF_SAMPLE_IP|PERF_SAMPLE_TID|PERF_SAMPLE_TIME|PERF_SAMPLE_CPU;
        if (selection_.mask) {
            a.sample_type|=PERF_SAMPLE_REGS_USER;
            a.sample_regs_user=selection_.mask;
        }
        if (selection_.stack) {
            a.sample_type|=PERF_SAMPLE_STACK_USER;
            a.sample_stack_user=stackBytes;
        }
        a.use_clockid=1;
        a.clockid=CLOCK_MONOTONIC;
        const unsigned recordBudget=selection_.stack?2048:selection_.mask?192:80;
        a.wakeup_events=std::max(1U,std::min(selection_.stack?16U:256U,budget/recordBudget));
        event_.fd=int(syscall(__NR_perf_event_open,&a,tid_,-1,-1,PERF_FLAG_FD_CLOEXEC));
        if (event_.fd<0) perfFailure();
        ring_.setup(event_.fd,budget);
    }
    void enable() {
        // perf_event_open accepts a numeric TID. Recheck the original pinned
        // task directory after opening, before enabling the event.
        check();
        if (ioctl(event_.fd,PERF_EVENT_IOC_ENABLE,0)<0) perfFailure();
        armed_=true;
    }
    void disable() {
        if (armed_ && ioctl(event_.fd,PERF_EVENT_IOC_DISABLE,0)<0) perfFailure();
        armed_=false;
    }
    ~Point() {
        if (armed_) ioctl(event_.fd,PERF_EVENT_IOC_DISABLE,0);
    }
    int fd() const {return event_.fd;}
    bool configureCondition(const ConditionRule &rule,string &error) {
        if (condition_) {
            error="条件采集已经启动";
            return false;
        }
        if (rule.tag!=tag_ || tag_.empty()) {
            error="条件采集点编号与当前点不匹配";
            return false;
        }
        if (selection_.fields.empty() || rule.fieldIndex>=selection_.fields.size()) {
            error="条件变量没有随采集点选中";
            return false;
        }
        if (!supported(selection_.fields[rule.fieldIndex])) {
            error="条件变量不是设备支持的数值类型";
            return false;
        }
        auto capture=std::make_unique<ConditionCapture>();
        if (!capture->configure(rule,{},&error) || !capture->arm(&error)) return false;
        condition_=std::move(capture);
        return true;
    }
    std::optional<ConditionSegment> clearCondition() {
        if (!condition_) return std::nullopt;
        const auto segment=condition_->finish("用户停止");
        condition_.reset();
        conditionValues_.clear();
        return segment;
    }
    string acknowledgement() {
        check();
        readCount();
        nextReport_=monotonicNs()+idleNs;
        return "{\"type\":\"armed\",\"tid\":"+to_string(tid_)+",\"every\":"+to_string(every_)+
               ",\"offset\":\""+to_string(offset_)+"\",\"pc\":\""+to_string(pc_)+"\""+
               selection_.confirmed()+suffix_+",\"conditionDevice\":true}";
    }
    void drain(Channel &out,bool finish) {
        if (finish) disable();
        auto *meta=ring_.meta;
        const uint64_t head=__atomic_load_n(&meta->data_head,__ATOMIC_ACQUIRE);
        check();
        readCount();
        const uint64_t size=meta->data_size;
        if (head-tail_>size) invalidRecord();
        const auto *data=reinterpret_cast<const unsigned char*>(meta)+meta->data_offset;
        unsigned n=0;
        string rows;
        while (tail_<head) {
            perf_event_header h{};
            Record record{data,size,tail_,head-tail_};
            record.copy(&h,sizeof(h));
            if (h.size<sizeof(h) || h.size>head-tail_) invalidRecord();
            record.left=h.size;
            if (h.type==PERF_RECORD_SAMPLE) {
                const auto e=record.take<Event>();
                if (e.pid!=uint32_t(target_.pid) || e.tid!=uint32_t(tid_) || e.pc!=pc_ ||
                    !e.ns || e.ns<lastTime_) invalidRecord();
                lastTime_=e.ns;
                ++samples_;
                string eventRow="[\""+to_string(e.ns)+"\","+to_string(e.cpu);
                selection_.append(eventRow,record,condition_?&conditionValues_:nullptr);
                eventRow+=']';
                if (condition_) {
                    const auto field=condition_->rule().fieldIndex;
                    const auto value=field<conditionValues_.size()?
                        conditionValues_[field]:std::nullopt;
                    string conditionError;
                    const auto segment=condition_->push({e.ns,value,eventRow},&conditionError);
                    if (segment) sendCondition(out,spool_,*segment);
                    if (!conditionError.empty()) {
                        out.send("{\"type\":\"condition-failed\",\"tag\":"+
                                 jsonString(tag_)+",\"message\":"+
                                 jsonString(conditionError)+"}");
                        condition_.reset();
                        conditionValues_.clear();
                    }
                }
                if (n) rows+=',';
                rows+=eventRow;
                if (++n==256) {batch(out,rows); n=0; rows.clear();}
            } else if (h.type==PERF_RECORD_LOST) {
                struct { perf_event_header header; uint64_t id,lost; } loss{};
                if (h.size!=sizeof(loss)) invalidRecord();
                record.copy(&loss,sizeof(loss));
                lost_+=loss.lost;
            } else if (h.type==PERF_RECORD_THROTTLE) ++throttle_;
            else if (h.type==PERF_RECORD_COMM && (h.misc&PERF_RECORD_MISC_COMM_EXEC)) stale();
            tail_+=h.size;
        }
        __atomic_store_n(&meta->data_tail,tail_,__ATOMIC_RELEASE);
        if (n || (!finish && monotonicNs()>=nextReport_)) batch(out,rows);
        if (finish) {
            if (condition_) {
                const auto segment=condition_->finish("用户停止");
                if (segment) sendCondition(out,spool_,*segment);
                condition_.reset();
                conditionValues_.clear();
            }
            // A full ring may have no room to emit its pending LOST record.
            // Compare only after disable and final drain, never mid-batch.
            const auto expected=hits_/every_;
            if (samples_>expected) invalidRecord();
            lost_=std::max(lost_,expected-samples_);
            out.send("{\"type\":\"done\""+totals()+"}");
        }
    }
    bool throttled() const {return throttle_!=0;}
};

string_view take(string_view &args,char separator=' ') {
    const auto end=args.find(separator);
    const auto field=args.substr(0,end);
    if (field.empty() || (end!=args.npos && end+1==args.size()))
        throw Error("command","采集点参数不完整");
    args.remove_prefix(end==args.npos?args.size():end+1);
    return field;
}

int threadId(string_view arg) {
    const auto n=number(arg);
    if (!n || n>INT32_MAX) throw Error("command","线程编号超出允许范围");
    return int(n);
}

double realNumber(string_view arg) {
    string text(arg);
    char *end=nullptr;
    errno=0;
    const double value=std::strtod(text.c_str(),&end);
    if (errno==ERANGE || !end || end!=text.c_str()+text.size() || !std::isfinite(value))
        throw Error("command","条件阈值必须是有限十进制数");
    return value;
}

string realText(double value) {
    char text[64];
    std::snprintf(text,sizeof(text),"%.17g",value);
    return text;
}

bool validSessionNonce(string_view value) {
    if (value.empty() || value.size()>128) return false;
    for (const unsigned char c:value)
        if (!(std::isalnum(c) || c=='-' || c=='_' || c=='.')) return false;
    return true;
}

string problem(const char *type,const string &tag,const Error &e) {
    return "{\"type\":"+jsonString(type)+",\"tag\":"+jsonString(tag)+
           ",\"code\":"+jsonString(e.code)+",\"message\":"+jsonString(e.what())+"}";
}

class Session {
    struct Active {
        string tag; // Empty only for the original single ARM protocol.
        std::unique_ptr<Point> point;
    };
    Target target_;
    std::vector<Active> active_;
    bool lastGroup_=false;
    Channel &out_;
    uint64_t expires_=monotonicNs()+leaseNs,next_=0;
    string input_;
    std::deque<std::pair<uint64_t,Catalogue>> catalogues_;
    std::unique_ptr<SpoolWriter> spool_;
    spool::Config spoolConfig_;
    string spoolError_;

    string spoolStatus() const {
        if (!spool_)
            return ",\"ready\":false,\"message\":"+jsonString(
                spoolError_.empty()?"条件 spool 未启用":spoolError_);
        const auto stats=spool_->stats();
        return ",\"ready\":true,\"enqueued\":\""+to_string(stats.enqueued)+
               "\",\"written\":\""+to_string(stats.written)+
               "\",\"dropped\":\""+to_string(stats.dropped)+
               "\",\"queueDropped\":\""+to_string(stats.queueDropped)+
               "\",\"writeFailed\":\""+to_string(stats.writeFailed)+
               "\",\"pending\":\""+to_string(stats.pending)+
               "\",\"pendingBytes\":\""+to_string(stats.pendingBytes)+
               "\",\"message\":"+jsonString(stats.error);
    }

    void spoolPage(string_view args,bool includePayload) {
        uint64_t after=0;
        size_t limit=64,maxBytes=256*1024;
        if (!args.empty()) {
            after=number(take(args));
            limit=static_cast<size_t>(number(take(args)));
            maxBytes=static_cast<size_t>(number(take(args)));
            if (!args.empty()) throw Error("command","CONDITION-SPOOL 分页参数过多");
        }
        if (!limit || limit>256 || !maxBytes || maxBytes>512*1024)
            throw Error("command","CONDITION-SPOOL 分页上限超出允许范围");
        if (!spool_)
            throw Error("spool",spoolError_.empty()?"条件 spool 未启用":spoolError_);
        spool::Page page;
        string error;
        if (!spool_->read(after,limit,maxBytes,page,&error))
            throw Error("spool",error);
        string out="{\"type\":\"condition-spool-"+
            string(includePayload?"get":"list")+"\",\"afterOrdinal\":\""+
            to_string(after)+"\",\"nextOrdinal\":\""+
            to_string(page.nextOrdinal)+"\",\"hasMore\":"+
            string(page.hasMore?"true":"false")+",\"records\":[";
        for (const auto &record:page.records) {
            if (out.back()!='[') out+=',';
            out+="{\"ordinal\":\""+to_string(record.ordinal)+
                "\",\"timestampNs\":\""+to_string(record.timestampNs)+
                "\",\"bytes\":"+to_string(record.payload.size());
            if (includePayload) out+=",\"payload\":"+jsonString(record.payload);
            out+='}';
        }
        out+="]"+spoolStatus()+"}";
        out_.send(out);
        next_=monotonicNs()+idleNs;
    }

    void spoolClear() {
        if (!spool_)
            throw Error("spool",spoolError_.empty()?"条件 spool 未启用":spoolError_);
        string error;
        if (!spool_->clear(&error)) throw Error("spool",error);
        out_.send("{\"type\":\"condition-spool-cleared\""+spoolStatus()+"}");
        next_=monotonicNs()+idleNs;
    }

    void spoolDiscover() {
        if (!spool_)
            throw Error("spool",spoolError_.empty()?"条件 spool 未启用":spoolError_);
        auto identity=spoolConfig_.identity;
        identity.sessionNonce.clear();
        std::vector<spool::Discovery> sessions;
        string error;
        if (!spool::SpoolStore::discover(spoolConfig_.directory,identity,sessions,&error))
            throw Error("spool",error.empty()?"无法发现条件 spool 会话":error);
        string out="{\"type\":\"condition-spool-discover\",\"sessions\":[";
        for (const auto &session:sessions) {
            if (out.back()!='[') out+=',';
            out+="{\"sessionNonce\":"+jsonString(session.identity.sessionNonce)+
                ",\"bytes\":\""+to_string(session.bytes)+
                "\",\"modifiedNs\":\""+to_string(session.modifiedNs)+
                "\",\"hasRecords\":"+(session.hasRecords?"true":"false")+"}";
        }
        out+="]"+spoolStatus()+"}";
        out_.send(out);
        next_=monotonicNs()+idleNs;
    }

    void spoolHistoricalPage(string_view args) {
        if (!active_.empty())
            throw Error("busy","请先卸载采集点，再读取历史条件 spool");
        const auto nonce=string(take(args));
        if (!validSessionNonce(nonce))
            throw Error("command","条件 spool 会话 nonce 无效");
        uint64_t after=0;
        size_t limit=64,maxBytes=256*1024;
        if (!args.empty()) {
            after=number(take(args));
            limit=static_cast<size_t>(number(take(args)));
            maxBytes=static_cast<size_t>(number(take(args)));
            if (!args.empty()) throw Error("command","CONDITION-SPOOL 历史分页参数过多");
        }
        if (!limit || limit>256 || !maxBytes || maxBytes>512*1024)
            throw Error("command","条件 spool 分页上限超出允许范围");
        auto identity=spoolConfig_.identity;
        identity.sessionNonce=nonce;
        std::vector<spool::Discovery> sessions;
        string error;
        if (!spool::SpoolStore::discover(spoolConfig_.directory,identity,sessions,&error) ||
            sessions.empty())
            throw Error("spool","找不到指定的条件 spool 会话");
        spool::Config config=spoolConfig_;
        config.identity=identity;
        spool::SpoolStore store;
        if (!store.open(config,&error))
            throw Error("spool",error.empty()?"无法校验历史条件 spool":error);
        spool::Page page;
        if (!store.read(after,limit,maxBytes,page,&error))
            throw Error("spool",error.empty()?"无法读取历史条件 spool":error);
        string out="{\"type\":\"condition-spool-get\",\"historical\":true,\"sessionNonce\":"+
            jsonString(nonce)+",\"afterOrdinal\":\""+to_string(after)+
            "\",\"nextOrdinal\":\""+to_string(page.nextOrdinal)+
            "\",\"hasMore\":"+(page.hasMore?"true":"false")+",\"records\":[";
        for (const auto &record:page.records) {
            if (out.back()!='[') out+=',';
            out+="{\"ordinal\":\""+to_string(record.ordinal)+
                "\",\"timestampNs\":\""+to_string(record.timestampNs)+
                "\",\"bytes\":"+to_string(record.payload.size())+
                ",\"payload\":"+jsonString(record.payload)+'}';
        }
        out+="],\"ready\":true}";
        out_.send(out);
        next_=monotonicNs()+idleNs;
    }

    bool conditionSpool(string_view line) {
        try {
            if (line=="CONDITION-SPOOL CLEAR") spoolClear();
            else if (line=="CONDITION-SPOOL DISCOVER") spoolDiscover();
            else if (line=="CONDITION-SPOOL LIST") spoolPage({},false);
            else if (line.compare(0,21,"CONDITION-SPOOL LIST ")==0)
                spoolPage(line.substr(21),false);
            else if (line=="CONDITION-SPOOL GET") spoolPage({},true);
            else if (line.compare(0,20,"CONDITION-SPOOL GET ")==0)
                spoolPage(line.substr(20),true);
            else if (line.compare(0,28,"CONDITION-SPOOL GET-SESSION ")==0)
                spoolHistoricalPage(line.substr(28));
            else throw Error("command","无效的 CONDITION-SPOOL 命令");
        } catch (const Error &e) {
            target_.check();
            out_.send(problem("condition-spool-rejected",{},e));
        }
        return true;
    }

    void validateBuild(string_view &args) const {
        if (take(args)!=target_.build)
            throw Error("build","采集点 Build ID 与运行映像不匹配，请重新选择进程");
    }

    void locals(string_view args) {
        const auto space=args.find(' ');
        if (space==args.npos) throw Error("command","缺少源码位置参数。");
        if (args.substr(0,space)!=target_.build) throw Error("build","局部变量目录与运行映像不匹配。");
        const auto offset=number(args.substr(space+1));
        target_.check();
        target_.address(offset);
        // Cache only the device's own validated location plan. The desktop
        // selects IDs, never registers, addresses, byte counts or expressions.
        auto catalogue=inspect(target_.exe.fd,offset);
        target_.check();
        string s="{\"type\":\"locals\",\"buildId\":"+jsonString(target_.build)+
                 ",\"offset\":\""+to_string(offset)+"\",\"note\":"+jsonString(catalogue.note)+",\"fields\":[";
        for (size_t i=0;i<catalogue.fields.size();++i) {
            const auto &f=catalogue.fields[i];
            if (i) s+=',';
            const string reason=f.reason.empty() && !supported(f)?"当前架构不支持此类型或寄存器":f.reason;
            s+="{\"id\":"+to_string(i)+",\"name\":"+jsonString(f.name)+",\"type\":"+jsonString(f.type)+
                ",\"location\":"+jsonString(f.location)+",\"reason\":"+jsonString(reason)+
                ",\"kind\":"+jsonString(string(1,f.kind))+",\"bytes\":"+to_string(f.bytes)+"}";
        }
        const auto old=std::find_if(catalogues_.begin(),catalogues_.end(),
            [offset](const auto &entry){return entry.first==offset;});
        if (old!=catalogues_.end()) catalogues_.erase(old);
        catalogues_.emplace_front(offset,std::move(catalogue));
        if (catalogues_.size()>2*maxPoints) catalogues_.pop_back();
        out_.send(s+"]}");
        next_=monotonicNs()+idleNs;
    }

    Config parsePoint(string_view args,const string &tag) const {
        const char separator=tag.empty()?' ':':';
        Config cfg{};
        cfg.tag=tag;
        cfg.tid=threadId(take(args,separator));
        cfg.start=take(args,separator);
        number(cfg.start);
        cfg.offset=number(take(args,separator));
        cfg.every=number(take(args,separator));
        if (!cfg.every || cfg.every>1000000)
            throw Error("command","抽样间隔超出允许范围");
        if (tag.empty() && args.empty()) return cfg;
        if (!tag.empty() && args=="-") return cfg;
        if (args.empty()) throw Error("command","请选择变量编号或使用 - 仅记录事件");
        const auto found=std::find_if(catalogues_.begin(),catalogues_.end(),
            [&](const auto &entry){return entry.first==cfg.offset;});
        if (found==catalogues_.end() || found->second.fields.empty() ||
            (tag.empty() && found!=catalogues_.begin()))
            throw Error("locals","请先获取当前采集点的局部变量目录。");
        cfg.selection.select(found->second,args);
        return cfg;
    }

    void slots(string_view args) {
        validateBuild(args);
        const auto tid=threadId(take(args));
        const auto start=take(args);
        number(start);
        const auto n=availableSlots(target_,tid,start,number(args));
        out_.send("{\"type\":\"slots\",\"tid\":"+to_string(tid)+
                  ",\"available\":"+to_string(n)+",\"capped\":"+(n==maxPoints?"true":"false")+"}");
    }

    void condition(string_view args) {
        if (active_.empty()) throw Error("busy","请先启动采集点");
        const auto tag=string(take(args));
        const auto field=number(take(args));
        const auto comparator=number(take(args));
        ConditionRule rule;
        rule.tag=tag;
        rule.fieldIndex=static_cast<size_t>(field);
        rule.comparator=static_cast<ConditionComparator>(comparator);
        rule.threshold=realNumber(take(args));
        rule.preWindowNs=number(take(args));
        rule.postWindowNs=number(take(args));
        rule.cooldownNs=number(take(args));
        const auto repeat=number(take(args));
        if (repeat>1) throw Error("command","CONDITION 重复标志无效");
        rule.repeat=repeat!=0;
        if (!args.empty()) rule.historyCapacity=number(take(args));
        if (rule.historyCapacity==0 || !args.empty())
            throw Error("command","CONDITION 缓存容量无效");
        auto found=std::find_if(active_.begin(),active_.end(),
            [&](const Active &item){return item.tag==tag;});
        if (found==active_.end()) throw Error("command","找不到指定采集点");
        string error;
        if (!found->point->configureCondition(rule,error))
            throw Error("condition",error);
        out_.send("{\"type\":\"condition-armed\",\"tag\":"+jsonString(tag)+
                  ",\"fieldIndex\":"+to_string(rule.fieldIndex)+
                  ",\"comparator\":"+to_string(static_cast<unsigned>(rule.comparator))+
                  ",\"threshold\":\""+realText(rule.threshold)+"\""+
                  ",\"preWindowNs\":\""+to_string(rule.preWindowNs)+"\""+
                  ",\"postWindowNs\":\""+to_string(rule.postWindowNs)+"\""+
                  ",\"cooldownNs\":\""+to_string(rule.cooldownNs)+"\""+
                  ",\"repeat\":"+(rule.repeat?"true":"false")+
                  ",\"historyCapacity\":"+to_string(rule.historyCapacity)+"}");
        next_=monotonicNs()+flushNs;
    }

    void conditionOff(string_view args) {
        if (args.empty()) throw Error("command","CONDITION-OFF 缺少采集点编号");
        const auto tag=string(take(args));
        if (!args.empty()) throw Error("command","CONDITION-OFF 参数过多");
        auto found=std::find_if(active_.begin(),active_.end(),
            [&](const Active &item){return item.tag==tag;});
        if (found==active_.end()) throw Error("command","找不到指定采集点");
        const auto segment=found->point->clearCondition();
        if (segment) sendCondition(out_,spool_.get(),*segment);
        out_.send("{\"type\":\"condition-disarmed\",\"tag\":"+jsonString(tag)+"}");
        next_=monotonicNs()+flushNs;
    }

    void arm(string_view args,bool group,string &tag) {
        lastGroup_=group;
        validateBuild(args);
        std::vector<Config> plan;
        if (!group) plan.push_back(parsePoint(args,{}));
        else while (!args.empty()) {
            tag.clear();
            auto item=take(args);
            const auto id=take(item,':');
            if (plan.size()>=maxPoints || id.size()!=1 || id[0]<'A' || id[0]>'P')
                throw Error("command","采集点编号必须为 A 至 P，最多 16 个点");
            tag=id;
            auto cfg=parsePoint(item,tag);
            for (const auto &other:plan) {
                if (other.tag==tag) throw Error("duplicate","采集点编号重复");
                if (other.tid==cfg.tid && other.offset==cfg.offset)
                    throw Error("duplicate","同一线程上的相同指令只能配置一个采集点");
            }
            plan.push_back(std::move(cfg));
        }
        if (plan.empty()) throw Error("command","请至少配置一个采集点");

        // Keep the nominal total data-ring budget within 384 KiB. Each
        // mapping needs one extra metadata page and at least one data page.
        unsigned bytes=ringLimit;
        while (plan.size()*bytes>3*ringLimit) bytes/=2;
        std::vector<Active> pending;
        for (;;) {
            try {
                for (const auto &cfg:plan) {
                    tag=cfg.tag;
                    pending.push_back({tag,std::make_unique<Point>(target_,cfg,bytes,spool_.get())});
                }
                break;
            } catch (const Error &e) {
                // All descriptors are still disabled. Roll back before
                // retrying with smaller rings on low-memlock devices.
                if (string_view(e.code)!="memlock" || !group || bytes<=16384 ||
                    bytes<=sysconf(_SC_PAGESIZE)) throw;
                pending.clear();
                bytes/=2;
            }
        }
        // No success is published before every point has passed. Enabling is
        // sequential, not simultaneous. Destruction unwinds a partial start.
        for (auto &a:pending) {
            tag=a.tag;
            a.point->enable();
        }
        std::vector<string> replies;
        for (auto &a:pending) {
            tag=a.tag;
            replies.push_back(a.point->acknowledgement());
        }
        active_=std::move(pending);
        for (const auto &s:replies) out_.send(s);
        if (group) out_.send("{\"type\":\"started\",\"count\":"+to_string(active_.size())+"}");
        next_=monotonicNs()+flushNs;
    }

    void failed(Active &a,const Error &e) {
        const string_view code=e.code;
        // An invalid process image, permission loss or a broken channel
        // invalidates all points. A retired worker only affects its own tags.
        if (a.tag.empty() || (code!="thread" && code!="slots" && code!="perf" && code!="throttle"))
            throw e;
        target_.check();
        a.point.reset();
        out_.send(problem("failed",a.tag,e));
    }
    void prune() {
        active_.erase(std::remove_if(active_.begin(),active_.end(),
                        [](const auto &a){return !a.point;}),active_.end());
        if (active_.empty()) {
            if (lastGroup_) out_.send("{\"type\":\"ended\"}");
            next_=monotonicNs()+idleNs;
        }
    }
    void disarm(string_view tag) {
        // A thread may have exited while DISARM was in flight. Its terminal
        // acknowledgement (and possibly ended) was already sent by drain().
        if (active_.empty()) return;
        // Disable all selected descriptors first. Draining a busy ring must
        // not prolong execution of the other breakpoints in the group.
        for (auto &a:active_) {
            if (!tag.empty() && tag!=a.tag) continue;
            try {a.point->disable();}
            catch (const Error &e) {failed(a,e);}
        }
        for (auto &a:active_) {
            if (!a.point || (!tag.empty() && tag!=a.tag)) continue;
            try {
                a.point->drain(out_,true);
                a.point.reset();
            } catch (const Error &e) {failed(a,e);}
        }
        prune();
    }
    bool command(string_view line) {
        if (line=="STOP") return false;
        if (line=="PING") expires_=monotonicNs()+leaseNs;
        else if (line.compare(0,15,"CONDITION-SPOOL")==0 &&
                 (line.size()==15 || line[15]==' ')) {
            conditionSpool(line);
        }
        else if (active_.empty() && line=="LIST") {
            out_.send(target_.list());
            next_=monotonicNs()+idleNs;
        } else if (active_.empty() && line.substr(0,7)=="LOCALS ") {
            locals(line.substr(7));
        } else if (active_.empty() && line.substr(0,4)=="ARM ") {
            string tag;
            arm(line.substr(4),false,tag);
        } else if (line.substr(0,6)=="GROUP " || line.substr(0,6)=="SLOTS ") {
            string tag;
            try {
                if (line.front()=='S') slots(line.substr(6));
                else {
                    if (!active_.empty()) throw Error("busy","请先卸载正在运行的采集点。");
                    arm(line.substr(6),true,tag);
                }
            } catch (const Error &e) {
                if (string_view(e.code)=="overload" || string_view(e.code)=="identity") throw;
                target_.check();
                out_.send(problem("rejected",tag,e));
            }
        } else if (!active_.empty() && line.compare(0,14,"CONDITION-OFF ")==0) {
            try { conditionOff(line.substr(14)); }
            catch (const Error &e) {
                target_.check();
                out_.send(problem("condition-rejected",{},e));
            }
        } else if (!active_.empty() && line.compare(0,10,"CONDITION ")==0) {
            try { condition(line.substr(10)); }
            catch (const Error &e) {
                target_.check();
                out_.send(problem("condition-rejected",{},e));
            }
        } else if ((!active_.empty() || lastGroup_) && line=="DISARM") {
            disarm({});
        } else if (lastGroup_ && line.size()==8 && line.substr(0,7)=="DISARM " &&
                   line[7]>='A' && line[7]<='P') {
            disarm(line.substr(7));
        } else throw Error("command","无效的采集点命令或当前状态不允许此操作");
        return true;
    }
    bool receive() {
        char buf[512];
        const auto n=read(STDIN_FILENO,buf,sizeof(buf));
        if (n<=0) return n<0 && errno==EINTR;
        for (ssize_t i=0;i<n;++i) {
            if (buf[i]=='\n') {
                if (!command(input_)) return false;
                input_.clear();
            } else {
                if (input_.size()>=4096) throw Error("command","采集点指令过长");
                input_+=buf[i];
            }
        }
        return true;
    }
public:
    Session(int pid,string_view ticks,string_view boot,Channel &out)
        : target_(pid,ticks,boot),out_(out) {
        spool::Config config;
        if (const auto *dir=std::getenv("EMBWAVE_SPOOL_DIR"); dir && *dir)
            config.directory=dir;
        else if (const auto *runtime=std::getenv("XDG_RUNTIME_DIR"); runtime && *runtime)
            config.directory=string(runtime)+"/embwave";
        else config.directory="/tmp/embwave-"+to_string(getuid());
        config.identity.pid=uint64_t(target_.pid);
        config.identity.startTicks=target_.ticks;
        config.identity.bootId=target_.boot;
        config.identity.buildId=target_.build;
        try {
            std::random_device random;
            config.identity.sessionNonce=to_string(monotonicNs())+"-"+
                to_string(random())+"-"+to_string(random());
        } catch (...) {
            config.identity.sessionNonce=to_string(monotonicNs())+"-"+to_string(getpid());
        }
        spoolConfig_=config;
        try { spool_=std::make_unique<SpoolWriter>(spoolConfig_); }
        catch (const std::exception &e) { spoolError_=e.what(); }
    }
    void run(volatile sig_atomic_t &stopping) {
        command("LIST");
        while (!stopping && out_.flush()) {
            const auto now=monotonicNs();
            out_.check(now);
            if (now>=expires_) throw Error("timeout","采集点控制心跳超时，已停止采集");
            pollfd fds[maxPoints+2]={{STDIN_FILENO,POLLIN,0},
                                     {STDOUT_FILENO,short(out_.pending()?POLLOUT:0),0}};
            for (size_t i=0;i<active_.size();++i) fds[i+2]={active_[i].point->fd(),POLLIN,0};
            const auto deadline=std::min(next_,expires_);
            const int rc=poll(fds,active_.size()+2,now>=deadline?0:int((deadline-now+999999)/1000000));
            if (rc<0 && errno==EINTR) continue;
            if (rc<0) throw Error("io","采集点通道错误");
            const short closed=POLLHUP|POLLERR|POLLNVAL;
            if (stopping || (fds[1].revents&closed) || (fds[0].revents&closed)) return;
            if (fds[0].revents&POLLIN) {
                if (!receive()) return;
                // A command can reconfigure the vector, even reusing old fds.
                continue;
            }
            const bool sweep=monotonicNs()>=next_;
            if (!active_.empty()) {
                if (sweep) next_=monotonicNs()+flushNs;
                for (size_t i=0;i<active_.size();++i) {
                    auto &a=active_[i];
                    const auto revents=fds[i+2].revents;
                    if (!sweep && !revents) continue;
                    try {
                        a.point->drain(out_,false);
                        if (revents&closed) threadGone();
                        if (a.point->throttled()) {
                            if (a.tag.empty()) a.point->drain(out_,true);
                            throw Error(a.tag.empty()?"overload":"throttle",
                                        "内核对采集点限流，已卸载断点。请降低命中频率。");
                        }
                    } catch (const Error &e) {failed(a,e);}
                }
                prune();
            } else if (sweep) {
                target_.check();
                out_.send("{\"type\":\"idle\"}");
                next_=monotonicNs()+idleNs;
            }
        }
    }
};
} // namespace

int serve(int pid,string_view ticks,string_view boot,volatile sig_atomic_t &stopping) {
    Channel out;
    try {
        Session(pid,ticks,boot,out).run(stopping);
        return 0;
    } catch (const Error &e) {
        // Unwinding the session releases the kernel breakpoint first.
        out.enqueue(watch::failure(e));
        const auto deadline=monotonicNs()+500000000ULL;
        while (!stopping && out.flush() && out.pending() && monotonicNs()<deadline) {
            pollfd fd{STDOUT_FILENO,POLLOUT,0};
            if (poll(&fd,1,50)<0 && errno!=EINTR) break;
        }
        return 1;
    }
}
} // namespace embwave::point
