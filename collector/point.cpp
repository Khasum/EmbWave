#include "point.h"
#include "point_snapshot.h"
#include "sampler.h"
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
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <limits>
#include <memory>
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
    string ticks,build;
    File proc,exe,maps;
    struct stat identity{};
    uint16_t machine=0;

    Target(int id,string_view start,string_view boot) : pid(id),ticks(start) {
        File host(open("/proc/sys/kernel/random/boot_id",O_RDONLY|O_CLOEXEC));
        char data[64];
        if (boot.size()!=36 || read(host.fd,data,sizeof(data))!=37 || string_view(data,36)!=boot)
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
    void setup(int fd) {
        const long page=sysconf(_SC_PAGESIZE);
        if (page<=0 || page>65536) throw Error("unsupported","不支持的设备页大小");
        bytes=(1+131072/size_t(page))*size_t(page);
        void *p=mmap(nullptr,bytes,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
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
    void append(string &row,Record record) const {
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
            if (abi==PERF_SAMPLE_REGS_ABI_NONE) {row+="null";continue;}
            uint64_t raw=regs[f.reg];
            if (f.stack) {
                const auto sp=regs[spReg],address=raw+uint64_t(f.offset);
                if (!sp || (f.offset<0?address>raw:address<raw) || address<sp ||
                    f.bytes>bytes.left || address-sp>bytes.left-f.bytes) {
                    row+="null";
                    continue;
                }
                raw=0;
                bytes.copy(&raw,f.bytes,address-sp);
            }
            row+=scalar(f,raw);
        }
        row+=']';
    }
};

class Point {
    const Target &target_;
    int tid_;
    string start_;
    File thread_,event_;
    Mapping ring_;
    Selection selection_;
    uint64_t pc_,every_,tail_=0,lastTime_=0,hits_=0,samples_=0,lost_=0,throttle_=0;
    uint64_t nextReport_=0;
    bool armed_=false;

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
        return ",\"hits\":\""+to_string(hits_)+"\",\"lost\":\""+to_string(lost_)+
            "\",\"throttle\":\""+to_string(throttle_)+"\"";
    }
    void batch(Channel &out,const string &rows) {
        out.send("{\"type\":\"events\""+totals()+",\"events\":["+rows+"]}");
        nextReport_=monotonicNs()+idleNs;
    }
public:
    Point(const Target &target,int tid,string_view start,uint64_t offset,uint64_t every,Selection selection)
        : target_(target),tid_(tid),start_(start),thread_(target.openThread(tid)),
          selection_(std::move(selection)),pc_(target.address(offset)),every_(every) {
        if (thread_.fd<0) threadGone();
        check();
        perf_event_attr a{};
        a.size=sizeof(a);
        a.type=PERF_TYPE_BREAKPOINT;
        a.bp_type=HW_BREAKPOINT_X;
        a.bp_len=target_.machine==EM_AARCH64?HW_BREAKPOINT_LEN_4:HW_BREAKPOINT_LEN_8;
        a.bp_addr=pc_;
        a.pinned=1;
        a.disabled=1;
        a.exclude_kernel=1;
        a.exclude_hv=1;
        a.comm=1;
        a.comm_exec=1;
        a.read_format=PERF_FORMAT_TOTAL_TIME_ENABLED|PERF_FORMAT_TOTAL_TIME_RUNNING;
        a.sample_period=every;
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
        a.wakeup_events=selection_.stack?16:256;
        event_.fd=int(syscall(__NR_perf_event_open,&a,tid,-1,-1,PERF_FLAG_FD_CLOEXEC));
        if (event_.fd<0) perfFailure();
        ring_.setup(event_.fd);
        // perf_event_open accepts a numeric TID. Recheck the original pinned
        // task directory after opening, before enabling the event.
        check();
        if (ioctl(event_.fd,PERF_EVENT_IOC_ENABLE,0)<0) perfFailure();
        armed_=true;
    }
    ~Point() {
        if (armed_) ioctl(event_.fd,PERF_EVENT_IOC_DISABLE,0);
    }
    int fd() const {return event_.fd;}
    void announce(Channel &out) {
        check();
        readCount();
        out.send("{\"type\":\"armed\",\"tid\":"+to_string(tid_)+",\"every\":"+to_string(every_)+
                 ",\"pc\":\""+to_string(pc_)+"\""+selection_.confirmed()+"}");
        nextReport_=monotonicNs()+idleNs;
    }
    void drain(Channel &out,bool finish) {
        if (finish) {
            if (ioctl(event_.fd,PERF_EVENT_IOC_DISABLE,0)<0) perfFailure();
            armed_=false;
        }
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
                if (n) rows+=',';
                rows+="[\""+to_string(e.ns)+"\","+to_string(e.cpu);
                selection_.append(rows,record);
                rows+=']';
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

class Session {
    Target target_;
    std::unique_ptr<Point> point_;
    Channel &out_;
    uint64_t expires_=monotonicNs()+leaseNs,next_=0;
    string input_;
    Catalogue catalogue_;
    uint64_t cataloguedOffset_=0;

    void locals(string_view args) {
        const auto space=args.find(' ');
        if (space==args.npos) throw Error("command","缺少源码位置参数。");
        if (args.substr(0,space)!=target_.build) throw Error("build","局部变量目录与运行映像不匹配。");
        const auto offset=number(args.substr(space+1));
        target_.check();
        target_.address(offset);
        // Cache only the device's own validated location plan. The desktop
        // selects IDs, never registers, addresses, byte counts or expressions.
        catalogue_={};
        try {
            catalogue_=inspect(target_.exe.fd,offset);
        } catch (const std::runtime_error &e) {
            // Missing or unreadable symbols must not prevent event-only use.
            catalogue_.note=e.what();
        }
        target_.check();
        cataloguedOffset_=offset;
        string s="{\"type\":\"locals\",\"buildId\":"+jsonString(target_.build)+
                 ",\"offset\":\""+to_string(offset)+"\",\"note\":"+jsonString(catalogue_.note)+",\"fields\":[";
        for (size_t i=0;i<catalogue_.fields.size();++i) {
            const auto &f=catalogue_.fields[i];
            if (i) s+=',';
            const string reason=f.reason.empty() && !supported(f)?"当前架构不支持此类型或寄存器":f.reason;
            s+="{\"id\":"+to_string(i)+",\"name\":"+jsonString(f.name)+",\"type\":"+jsonString(f.type)+
                ",\"location\":"+jsonString(f.location)+",\"reason\":"+jsonString(reason)+
                ",\"kind\":"+jsonString(string(1,f.kind))+",\"bytes\":"+to_string(f.bytes)+"}";
        }
        out_.send(s+"]}");
        next_=monotonicNs()+idleNs;
    }

    void arm(string_view args) {
        std::array<string_view,5> fields{};
        for (auto &field:fields) {
            const auto end=args.find(' ');
            field=args.substr(0,end);
            if (field.empty()) throw Error("command","采集点参数不完整");
            args.remove_prefix(end==args.npos?args.size():end+1);
        }
        if (fields[0]!=target_.build) throw Error("build","采集点 Build ID 与运行映像不匹配，请重新选择进程");
        const auto tid=number(fields[1]),offset=number(fields[3]),every=number(fields[4]);
        number(fields[2]);
        if (!tid || tid>INT32_MAX || !every || every>1000000)
            throw Error("command","线程或抽样间隔超出允许范围");
        target_.check();
        Selection selection;
        if (!args.empty()) {
            if (offset!=cataloguedOffset_ || catalogue_.fields.empty())
                throw Error("locals","请先获取当前采集点的局部变量目录。");
            selection.select(catalogue_,args);
        }
        point_=std::make_unique<Point>(target_,int(tid),fields[2],offset,every,std::move(selection));
        point_->announce(out_);
        next_=monotonicNs()+flushNs;
    }
    bool command(string_view line) {
        if (line=="STOP") return false;
        if (line=="PING") expires_=monotonicNs()+leaseNs;
        else if (!point_ && line=="LIST") {
            out_.send(target_.list());
            next_=monotonicNs()+idleNs;
        } else if (!point_ && line.substr(0,7)=="LOCALS ") {
            locals(line.substr(7));
        } else if (!point_ && line.substr(0,4)=="ARM ") {
            arm(line.substr(4));
        } else if (point_ && line=="DISARM") {
            point_->drain(out_,true);
            point_.reset();
            next_=monotonicNs()+idleNs;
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
                if (input_.size()>=256) throw Error("command","采集点指令过长");
                input_+=buf[i];
            }
        }
        return true;
    }
public:
    Session(int pid,string_view ticks,string_view boot,Channel &out)
        : target_(pid,ticks,boot),out_(out) {}
    void run(volatile sig_atomic_t &stopping) {
        command("LIST");
        while (!stopping && out_.flush()) {
            const auto now=monotonicNs();
            out_.check(now);
            if (now>=expires_) throw Error("timeout","采集点控制心跳超时，已停止采集");
            pollfd fds[]={{STDIN_FILENO,POLLIN,0},{STDOUT_FILENO,short(out_.pending()?POLLOUT:0),0},
                         {point_?point_->fd():-1,POLLIN,0}};
            const auto deadline=std::min(next_,expires_);
            const int rc=poll(fds,3,now>=deadline?0:int((deadline-now+999999)/1000000));
            if (rc<0 && errno==EINTR) continue;
            if (rc<0) throw Error("io","采集点通道错误");
            const short closed=POLLHUP|POLLERR|POLLNVAL;
            if (stopping || (fds[1].revents&closed) || (fds[0].revents&closed)) return;
            if ((fds[0].revents&POLLIN) && !receive()) return;
            if (point_ && (fds[2].revents || monotonicNs()>=next_)) {
                point_->drain(out_,false);
                if (fds[2].revents&closed) threadGone();
                if (point_->throttled()) {
                    point_->drain(out_,true);
                    point_.reset();
                    throw Error("overload","内核对采集点限流，已卸载断点。请降低命中频率。");
                }
                next_=monotonicNs()+flushNs;
            } else if (!point_ && monotonicNs()>=next_) {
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
