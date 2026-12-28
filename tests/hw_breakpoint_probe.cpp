// EmbWave M11.0 feasibility test. No target PID, address or expression input:
// only a short-lived, forked copy of this fixture can be monitored.
#include <asm/perf_regs.h>
#include <linux/hw_breakpoint.h>
#include <linux/perf_event.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>
#include <poll.h>
#include <signal.h>
#include <time.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
using u64 = std::uint64_t;
using u32 = std::uint32_t;
#if defined(__aarch64__)
constexpr int idReg=PERF_REG_ARM64_X0, ptrReg=PERF_REG_ARM64_X1,
              spReg=PERF_REG_ARM64_SP, pcReg=PERF_REG_ARM64_PC;
constexpr int insnSize=HW_BREAKPOINT_LEN_4;
constexpr auto machine="arm64";
#elif defined(__x86_64__)
constexpr int idReg=PERF_REG_X86_DI, ptrReg=PERF_REG_X86_SI,
              spReg=PERF_REG_X86_SP, pcReg=PERF_REG_X86_IP;
constexpr int insnSize=HW_BREAKPOINT_LEN_8;
constexpr auto machine="x86_64";
#else
#error Supported architectures are Linux AArch64 and x86_64.
#endif
constexpr u64 mask=(1ULL<<idReg)|(1ULL<<ptrReg)|(1ULL<<spReg)|(1ULL<<pcReg);
constexpr unsigned stackBytes=256, pageCount=64;
constexpr unsigned slotLimit=17; // 16 architectural slots plus one capacity check.
struct Values { u32 tag; float temp; double velocity; };
static_assert(sizeof(Values)==16);
Values values(u32 n) { return {n^0xbeef1234U, float(n)*0.25f-17.5f, 3.5-double(n)*0.125}; }

// Force a real ABI call at each address, without patching the instruction stream.
// The caller's automatic object must be reconstructed from the perf stack copy.
template<unsigned I>
__attribute__((noinline)) u64 point(u64 id,const Values *local) {
    return id+local->tag+I;
}
using Point=u64 (*)(u64,const Values *);
template<std::size_t... I>
constexpr auto points(std::index_sequence<I...>) {
    return std::array<Point,sizeof...(I)>{&point<I>...};
}
constexpr auto targets=points(std::make_index_sequence<slotLimit>{});
Point volatile checkpoint=targets[0];
volatile u64 sink;

[[noreturn]] void error(const char *what) {
    const int e=errno;
    throw std::runtime_error(std::string(what)+": errno="+std::to_string(e)+" "+strerror(e));
}
u64 ns(clockid_t clock) {
    timespec t{};
    if (clock_gettime(clock,&t)) error("clock");
    return u64(t.tv_sec)*1000000000+t.tv_nsec;
}
struct Counts {u64 hits,enabled,running;};
Counts counts(int fd) {
    Counts c{};
    auto n=read(fd,&c,sizeof(c));
    if (n<0) error("read perf count");
    if (n!=sizeof(c)) throw std::runtime_error("short counter read (pinned event could not run)");
    return c;
}
void toggle(int fd,bool enabled) {
    if (ioctl(fd,enabled?PERF_EVENT_IOC_ENABLE:PERF_EVENT_IOC_DISABLE,0)) error("ioctl");
}
enum Mode { Base, Counter, Registers, Stack };
int openPoint(int tid,unsigned index,Mode mode,unsigned every=1) {
    perf_event_attr a{};
    a.size=sizeof(a);
    a.type=PERF_TYPE_BREAKPOINT;
    a.bp_type=HW_BREAKPOINT_X;
    a.bp_len=insnSize;
    a.bp_addr=reinterpret_cast<uintptr_t>(targets.at(index));
    a.disabled=1;
    a.pinned=1;
    a.exclude_kernel=1;
    a.exclude_hv=1;
    a.read_format=PERF_FORMAT_TOTAL_TIME_ENABLED|PERF_FORMAT_TOTAL_TIME_RUNNING;
    if (mode>=Registers) {
        // PERF_SAMPLE_PERIOD can change the software-event path's every-N behavior.
        a.sample_period=every;
        a.sample_type=PERF_SAMPLE_IP|PERF_SAMPLE_TID|PERF_SAMPLE_TIME|PERF_SAMPLE_CPU|PERF_SAMPLE_REGS_USER;
        a.sample_regs_user=mask;
        if (mode==Stack) {
            a.sample_type|=PERF_SAMPLE_STACK_USER;
            a.sample_stack_user=stackBytes;
        }
        a.use_clockid=1;
        a.clockid=CLOCK_MONOTONIC;
        a.wakeup_events=16;
    }
    return int(syscall(__NR_perf_event_open,&a,tid,-1,-1,PERF_FLAG_FD_CLOEXEC));
}
int capacity() {
    std::vector<int> fds;
    int limitErrno=0;
    for(unsigned i=0;i<slotLimit;++i) {
        int fd=openPoint(0,i,Counter);
        if(fd<0) {limitErrno=errno;break;}
        fds.push_back(fd);
        toggle(fd,true);
    }
    for(int k=0;k<3;++k) {
        const auto local=values(k);
        for (auto f:targets) sink=f(k,&local);
    }
    unsigned verified=0;
    for(int fd:fds) {
        toggle(fd,false);
        const auto c=counts(fd);
        if(c.hits==3 && c.running && c.running==c.enabled) ++verified;
        close(fd);
    }
    std::printf("{\"test\":\"slots\",\"arch\":\"%s\",\"opened\":%zu,\"verified\":%u,\"next_errno\":%d}\n",
                machine,fds.size(),verified,limitErrno);
    if (fds.empty()) {
        errno=limitErrno;
        if(errno==EPERM || errno==EACCES || errno==ENOSPC || errno==ENOENT || errno==ENODEV ||
            errno==ENOSYS || errno==EOPNOTSUPP) return 77;
        error("perf_event_open");
    }
    if(limitErrno && limitErrno!=ENOSPC) {errno=limitErrno;error("slot limit");}
    return verified==fds.size()?0:1;
}
struct Record {
    const unsigned char *p;
    std::size_t left;
    template<class T> T take() {
        if (left<sizeof(T)) throw std::runtime_error("short perf record");
        T v;
        std::memcpy(&v,p,sizeof(v));p+=sizeof(v);left-=sizeof(v);
        return v;
    }
};
struct Stats {
    u64 samples=0, regOK=0, stackOK=0, previous=0, lost=0, throttled=0, time=0, minStack=stackBytes;
    void parse(Record r,int tid,Mode mode,unsigned every) {
        const auto h=r.take<perf_event_header>();
        if (h.type==PERF_RECORD_THROTTLE) { ++throttled;return; }
        if (h.type==PERF_RECORD_LOST) {r.take<u64>();lost+=r.take<u64>();return;}
        if (h.type!=PERF_RECORD_SAMPLE) return;
        ++samples;
        const auto ip=r.take<u64>();
        const auto pid=r.take<u32>(),thread=r.take<u32>();
        const auto when=r.take<u64>();
        r.take<u64>(); // cpu + reserved
        if(r.take<u64>()!=PERF_SAMPLE_REGS_ABI_64) return;
        u64 regs[64]{};
        for(unsigned i=0;i<64;++i) if(mask&(1ULL<<i)) regs[i]=r.take<u64>();
        const u64 n=regs[idReg],ptr=regs[ptrReg],sp=regs[spReg];
        const bool valid=(pid==u32(tid) && thread==u32(tid) && when>time &&
            ip==reinterpret_cast<uintptr_t>(targets[0]) && ip==regs[pcReg] &&
            n>previous && n==samples*every && sp && ptr>=sp);
        time=when;previous=n;
        if(valid) ++regOK;
        if(mode!=Stack) return;
        const auto size=r.take<u64>();
        if(!size) {minStack=0;return;}
        if(size>r.left || size>stackBytes) throw std::runtime_error("invalid perf stack size");
        const auto *bytes=r.p;
        r.p+=size;r.left-=size;
        const auto used=r.take<u64>();
        minStack=std::min(minStack,used);
        if(!valid || used>size || used<sizeof(Values) || ptr-sp>used-sizeof(Values)) return;
        const auto want=values(u32(n));
        if (!std::memcmp(bytes+(ptr-sp),&want,sizeof(want))) ++stackOK;
    }
};
class Ring {
    perf_event_mmap_page *meta=nullptr;
    std::size_t length=0;
    u64 tail=0;
public:
    explicit Ring(int fd) {
        if(fd<0) return;
        length=std::size_t(sysconf(_SC_PAGESIZE))*(pageCount+1);
        auto p=mmap(nullptr,length,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
        if(p==MAP_FAILED) error("perf mmap");
        meta=static_cast<perf_event_mmap_page*>(p);
    }
    ~Ring() { if(meta) munmap(meta,length); }
    void drain(Stats &out,int tid,Mode mode,unsigned every) {
        if(!meta) return;
        const u64 head=__atomic_load_n(&meta->data_head,__ATOMIC_ACQUIRE);
        const u64 size=meta->data_size;
        if(!size || meta->data_offset>length || size>length-meta->data_offset || head-tail>size)
            throw std::runtime_error("invalid ring");
        const auto *data=reinterpret_cast<unsigned char*>(meta)+meta->data_offset;
        const auto copy=[&](void *dst,u64 n) {
            const auto offset=tail%size,part=std::min(n,size-offset);
            std::memcpy(dst,data+offset,part);
            if(n>part) std::memcpy(static_cast<unsigned char*>(dst)+part,data,n-part);
        };
        while(tail<head) {
            perf_event_header h{};
            if(head-tail<sizeof(h)) throw std::runtime_error("partial header");
            copy(&h,sizeof(h));
            unsigned char record[1024];
            if(h.size<sizeof(h) || h.size>head-tail || h.size>sizeof(record))
                throw std::runtime_error("invalid record size");
            copy(record,h.size);
            out.parse({record,h.size},tid,mode,every);
            tail+=h.size;
        }
        __atomic_store_n(&meta->data_tail,tail,__ATOMIC_RELEASE);
    }
};

struct Cost { u64 total,p50,p99,max,wall,cpu,skipped; };
__attribute__((noinline)) u64 measure(unsigned i) {
    const Values local=values(i);
    const auto t=ns(CLOCK_MONOTONIC_RAW);
    sink=checkpoint(i,&local);
    return ns(CLOCK_MONOTONIC_RAW)-t;
}
Cost benchmark(unsigned count,unsigned hz) {
    std::vector<u64> lat(count,0);
    Cost r{};
    // Pacing is outside the measured call. Avoid bursts when a deadline is missed.
    const auto period=hz?1000000000ULL/hz:0;
    const auto start=ns(CLOCK_MONOTONIC), cpuStart=ns(CLOCK_THREAD_CPUTIME_ID);
    u64 next=start;
    for(unsigned i=1;i<=count;++i) {
        if(period) {
            next+=period;
            const u64 now=ns(CLOCK_MONOTONIC);
            if(now>=next) {
                const auto skip=(now-next)/period+1;
                r.skipped+=skip;
                next+=skip*period;
            }
            const timespec t{time_t(next/1000000000),long(next%1000000000)};
            int err;
            do {err=clock_nanosleep(CLOCK_MONOTONIC,TIMER_ABSTIME,&t,nullptr);} while(err==EINTR);
            if(err) _exit(4);
        }
        lat[i-1]=measure(i);
        r.total+=lat[i-1];
    }
    r.wall=ns(CLOCK_MONOTONIC)-start;
    r.cpu=ns(CLOCK_THREAD_CPUTIME_ID)-cpuStart;
    std::sort(lat.begin(),lat.end());
    r.p50=lat[(count-1)/2];r.p99=lat[(count*99-1)/100];r.max=lat.back();
    return r;
}
struct Child {
    int go[2],done[2];
    int pid=-1;
    Child(unsigned count,unsigned hz) {
        if(pipe(go) || pipe(done)) error("pipe");
        const auto owner=getpid();
        pid=fork();
        if(pid<0) error("fork");
        if(!pid) {
            close(go[1]);close(done[0]);
            if(prctl(PR_SET_PDEATHSIG,SIGKILL) || owner!=getppid()) _exit(2);
            char c;
            if(read(go[0],&c,1)!=1) _exit(3);
            const auto cost=benchmark(count,hz);
            if(write(done[1],&cost,sizeof(cost))!=sizeof(cost)) _exit(5);
            if(read(go[0],&c,1)!=1) _exit(6);
            _exit(0);
        }
        close(go[0]);close(done[1]);
    }
    ~Child() {
        close(go[1]);close(done[0]);
        if(pid>0) {
            kill(pid,SIGKILL);
            while(waitpid(pid,nullptr,0)<0 && errno==EINTR) {}
        }
    }
    void finish() {
        if(write(go[1],"q",1)!=1) error("finish");
        int status=0;
        if(waitpid(pid,&status,0)!=pid) error("waitpid");
        pid=-1;
        if(status) throw std::runtime_error("fixture failed");
    }
};
bool observe(const Child &child,Mode mode,unsigned every,unsigned count,unsigned hz,unsigned round,
             bool stall,bool sibling) {
    const int fd=mode==Base?-1:openPoint(child.pid,0,mode,every);
    if(mode!=Base && fd<0) error("perf_event_open on child");
    Ring ring(mode>=Registers?fd:-1);
    Stats s{};
    if(fd>=0) toggle(fd,true);
    if(write(child.go[1],"s",1)!=1) error("start");
    Cost cost{};
    const auto limit=ns(CLOCK_MONOTONIC)+6000000000ULL;
    for(;;) {
        pollfd fs[]={{child.done[0],POLLIN,0},{mode>=Registers && !stall?fd:-1,POLLIN,0}};
        if(poll(fs,2,200)<0 && errno!=EINTR) error("poll");
        if(ns(CLOCK_MONOTONIC)>limit) throw std::runtime_error("sample timeout");
        if(fs[0].revents) {
            if(read(child.done[0],&cost,sizeof(cost))!=sizeof(cost)) throw std::runtime_error("fixture ended early");
            break;
        }
        if(!stall) ring.drain(s,child.pid,mode,every);
    }
    Counts c{};
    if(fd>=0) {
        toggle(fd,false);
        ring.drain(s,child.pid,mode,every);
        c=counts(fd);
        close(fd);
    }
    const auto expected=mode>=Registers?count/every:0;
    const bool active=mode==Base || (c.hits==count && c.running && c.enabled==c.running);
    const bool complete=active &&
        s.samples==expected && s.regOK==expected && (mode!=Stack || s.stackOK==expected) &&
        !s.lost && !s.throttled;
    // A full ring may have no space to emit LOST before disable.
    const bool ok=stall ? (active && s.samples>0 && s.samples<expected && s.stackOK==s.samples) : complete;
    const char *modes[]={"baseline","count","regs","stack"};
    std::printf("{\"test\":\"trial\",\"arch\":\"%s\",\"mode\":\"%s\",\"round\":%u,\"hz\":%u,"
        "\"sibling\":%s,"
        "\"calls\":%u,\"every\":%u,\"stall\":%s,\"hits\":%llu,\"samples\":%llu,\"reg_ok\":%llu,\"stack_ok\":%llu,"
        "\"min_stack_bytes\":%llu,\"lost\":%llu,\"throttle\":%llu,\"enabled_ns\":%llu,\"running_ns\":%llu,"
        "\"mean_ns\":%.3f,\"p50_ns\":%llu,\"p99_ns\":%llu,\"max_ns\":%llu,\"cpu_ns\":%llu,"
        "\"elapsed_ns\":%llu,\"skipped\":%llu,\"ok\":%s}\n",
        machine,modes[mode],round,hz,sibling?"true":"false",count,every,stall?"true":"false",
        (unsigned long long)c.hits,(unsigned long long)s.samples,(unsigned long long)s.regOK,
        (unsigned long long)s.stackOK,(unsigned long long)(mode==Stack?s.minStack:0),
        (unsigned long long)s.lost,(unsigned long long)s.throttled,
        (unsigned long long)c.enabled,(unsigned long long)c.running,double(cost.total)/count,
        (unsigned long long)cost.p50,(unsigned long long)cost.p99,(unsigned long long)cost.max,
        (unsigned long long)cost.cpu,(unsigned long long)cost.wall,(unsigned long long)cost.skipped,ok?"true":"false");
    return ok;
}
bool trial(Mode mode,unsigned every,unsigned count,unsigned hz,unsigned round,bool stall=false,
           bool sibling=false) {
    Child child(count,hz);
    if (!sibling) {
        const bool ok=observe(child,mode,every,count,hz,round,stall,false);
        child.finish();
        return ok;
    }
    // Open perf in a different process under the same account. The parent
    // owns the fixture's lifetime and never passes an already-open perf fd.
    const auto owner=getpid();
    const auto observer=fork();
    if(observer<0) error("observer fork");
    if(observer==0) {
        if(prctl(PR_SET_PDEATHSIG,SIGKILL) || owner!=getppid()) _exit(2);
        try {
            const bool ok=observe(child,mode,every,count,hz,round,stall,true);
            std::fflush(stdout);
            _exit(ok?0:1);
        } catch(const std::exception &e) {
            std::fprintf(stderr,"sibling: %s\n",e.what());
            _exit(1);
        }
    }
    int status=0;
    if(waitpid(observer,&status,0)!=observer) error("observer waitpid");
    if(status) return false;
    child.finish();
    return true;
}
} // namespace

int main(int argc,char **argv) try {
    setvbuf(stdout,nullptr,_IOLBF,0);
    signal(SIGPIPE,SIG_IGN);
    alarm(45);
    const std::string arg=argc==1?"--check":argv[1];
    if(argc>2 || (arg!="--check" && arg!="--bench" && arg!="--burst" && arg!="--pressure")) {
        std::fprintf(stderr,"usage: hw_breakpoint_probe [--check|--bench|--burst|--pressure]\n");
        return 2;
    }
    if(int rc=capacity()) return rc;
    bool ok=true;
    if(arg=="--check") {
        ok&=trial(Base,1,1000,1000,1);
        ok&=trial(Counter,1,1000,1000,1);
        ok&=trial(Registers,1,1000,1000,1);
        ok&=trial(Stack,1,1000,1000,1);
        ok&=trial(Stack,10,1000,1000,1);
        ok&=trial(Stack,1,1000,1000,1,false,true);
    } else if(arg=="--bench") {
        for(unsigned pass=0;pass<4;++pass)
            for(unsigned i=0;i<4;++i)
                ok&=trial(Mode((pass+i)%4),1,5000,10000,pass+1);
    } else if(arg=="--pressure") {
        ok&=trial(Stack,1,20000,0,1,true);
        ok&=trial(Stack,1,1000,10000,2);
    } else {
        for(auto mode:{Base,Counter,Registers,Stack}) ok&=trial(mode,1,50000,0,1);
    }
    return ok?0:1;
} catch(const std::exception &e) {
    std::fprintf(stderr,"probe: %s\n",e.what());
    return 1;
}
