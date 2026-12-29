#include "scheduler.h"

#include <fcntl.h>
#include <linux/perf_event.h>
#include <sched.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cerrno>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <cstring>
#include <sstream>
#include <limits>

namespace embwave {
namespace {

constexpr size_t max_line = 16 * 1024;
constexpr size_t max_events = 4096;
constexpr size_t perf_ring_pages = 8;
constexpr size_t perf_max_cpus = 4096;

long perfEventOpen(struct perf_event_attr *attr,pid_t pid,int cpu,int group,unsigned long flags) {
#ifdef __NR_perf_event_open
    return syscall(__NR_perf_event_open,attr,pid,cpu,group,flags);
#else
    errno=ENOSYS;
    return -1;
#endif
}

std::string valueAfter(std::string_view line, std::string_view key) {
    const auto pos = line.find(key);
    if (pos == line.npos) return {};
    const auto begin = pos + key.size();
    const auto end = line.find_first_of(" \t\r\n", begin);
    return std::string(line.substr(begin, end == line.npos ? line.size() - begin : end - begin));
}

bool unsignedValue(std::string_view text, uint32_t &value) {
    if (text.empty()) return false;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size();
}

bool traceTimestamp(std::string_view text, uint64_t &value) {
    // ftrace timestamps are seconds with up to nanosecond precision. Parse
    // decimal digits directly so large boot times do not lose nanoseconds in
    // a double conversion.
    const auto dot = text.find('.');
    const auto whole = dot == text.npos ? text : text.substr(0, dot);
    uint64_t seconds = 0;
    if (whole.empty() || std::from_chars(whole.data(), whole.data() + whole.size(), seconds).ec != std::errc{})
        return false;
    uint64_t nanos = 0;
    if (dot != text.npos) {
        auto fraction = text.substr(dot + 1);
        if (fraction.empty()) return false;
        size_t digits = 0;
        for (const auto c : fraction) {
            if (c < '0' || c > '9' || digits == 9) return false;
            nanos = nanos * 10 + uint64_t(c - '0');
            ++digits;
        }
        while (digits++ < 9) nanos *= 10;
    }
    if (seconds > UINT64_MAX / 1000000000ULL) return false;
    value = seconds * 1000000000ULL + nanos;
    return true;
}

bool readCounter(std::string_view line, std::string_view key, uint64_t &value) {
    const auto pos = line.find(key);
    if (pos == line.npos) return false;
    const auto begin = pos + key.size();
    const auto end = line.find_first_of(" \t\r\n", begin);
    const auto text = line.substr(begin, end == line.npos ? line.size() - begin : end - begin);
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size();
}

std::string findTraceRoot() {
    for (const char *root : {"/sys/kernel/tracing", "/sys/kernel/debug/tracing"}) {
        const std::string path = std::string(root) + "/events/sched/sched_switch/enable";
        if (::access(path.c_str(), F_OK) == 0) return root;
    }
    return {};
}

} // namespace

bool parseTraceSwitchLine(std::string_view line, SchedulerSwitch &out) {
    const auto marker = line.find("sched_switch:");
    if (marker == line.npos) return false;
    const auto cpuBegin = line.find('[', 0);
    const auto cpuEnd = cpuBegin == line.npos ? line.npos : line.find(']', cpuBegin + 1);
    if (cpuBegin == line.npos || cpuEnd == line.npos) return false;
    int cpu = -1;
    const auto cpuText = line.substr(cpuBegin + 1, cpuEnd - cpuBegin - 1);
    const auto cpuResult = std::from_chars(cpuText.data(), cpuText.data() + cpuText.size(), cpu);
    if (cpuResult.ec != std::errc{} || cpuResult.ptr != cpuText.data() + cpuText.size() || cpu < 0)
        return false;
    const auto timestampColon = line.rfind(':', marker);
    if (timestampColon == line.npos) return false;
    const auto timestampStart = line.find_last_of(" \t", timestampColon);
    if (timestampStart == line.npos || timestampStart + 1 >= timestampColon) return false;
    const auto timestampText = line.substr(timestampStart + 1,
                                           timestampColon - timestampStart - 1);
    uint64_t timestamp = 0;
    if (!traceTimestamp(timestampText, timestamp)) return false;
    if (!unsignedValue(valueAfter(line, "prev_pid="), out.prev_pid) ||
        !unsignedValue(valueAfter(line, "next_pid="), out.next_pid))
        return false;
    out.timestamp_ns = timestamp;
    out.cpu = cpu;
    out.prev_comm = valueAfter(line, "prev_comm=");
    out.next_comm = valueAfter(line, "next_comm=");
    out.prev_state = valueAfter(line, "prev_state=");
    return true;
}

bool parsePerfSamplePayload(std::string_view payload, uint32_t fallback_cpu, SchedulerSwitch &out) {
    constexpr size_t fixed_size = 4 + 4 + 8 + 4 + 4 + 4;
    if (payload.size() < fixed_size || payload.size() > (1u << 20)) return false;
    const auto *bytes = reinterpret_cast<const unsigned char *>(payload.data());
    size_t at = 0;
    uint32_t pid = 0, tid = 0, cpu = fallback_cpu, unused = 0, raw_size = 0;
    uint64_t timestamp = 0;
    std::memcpy(&pid, bytes + at, sizeof(pid)); at += sizeof(pid);
    std::memcpy(&tid, bytes + at, sizeof(tid)); at += sizeof(tid);
    std::memcpy(&timestamp, bytes + at, sizeof(timestamp)); at += sizeof(timestamp);
    std::memcpy(&cpu, bytes + at, sizeof(cpu)); at += sizeof(cpu);
    std::memcpy(&unused, bytes + at, sizeof(unused)); at += sizeof(unused);
    std::memcpy(&raw_size, bytes + at, sizeof(raw_size)); at += sizeof(raw_size);
    (void)pid; (void)tid; (void)unused;
    if (at > payload.size() || raw_size < 64 || raw_size > payload.size() - at ||
        cpu > static_cast<uint32_t>(std::numeric_limits<int>::max())) return false;
    const auto *raw = bytes + at;
    const auto text = [&](size_t offset) {
        const auto *begin = reinterpret_cast<const char *>(raw + offset);
        return std::string(begin, strnlen(begin, 16));
    };
    out = SchedulerSwitch{};
    out.timestamp_ns = timestamp;
    out.cpu = static_cast<int>(cpu);
    std::memcpy(&out.prev_pid, raw + 24, sizeof(out.prev_pid));
    std::memcpy(&out.next_pid, raw + 56, sizeof(out.next_pid));
    out.prev_comm = text(8);
    out.next_comm = text(40);
    return true;
}

bool parsePerfLostRecord(std::string_view record, uint64_t &lost_count) {
    if (record.size() < sizeof(perf_event_header)) return false;
    perf_event_header header{};
    std::memcpy(&header, record.data(), sizeof(header));
    if (header.type != PERF_RECORD_LOST || header.size < sizeof(header) ||
        header.size > record.size()) return false;
    lost_count = 0;
    if (header.size >= sizeof(header) + 16) {
        std::memcpy(&lost_count, record.data() + sizeof(header) + 8, sizeof(lost_count));
    }
    if (lost_count == 0) lost_count = 1;
    return true;
}

SchedulerSampler::SchedulerSampler(SchedulerMode mode) {
    setup(mode);
}

SchedulerSampler::~SchedulerSampler() {
    close();
}

void SchedulerSampler::setup(SchedulerMode mode) {
    capability_.backend = mode == SchedulerMode::Perf ? "perf" : mode == SchedulerMode::Tracefs ? "tracefs" : mode == SchedulerMode::Auto ? "auto" : "off";
    if (mode == SchedulerMode::Off) {
        capability_.status = "CPU 调度事件采集未启用";
        return;
    }
    if (mode == SchedulerMode::Perf) { setupPerf(); return; }
    if (mode == SchedulerMode::Auto && setupTracefs()) return;
    if (mode == SchedulerMode::Tracefs) { setupTracefs(); return; }
    // Auto tries perf after tracefs. If both are unavailable, keep a useful
    // capability diagnostic instead of failing ordinary resource sampling.
    const auto tracefsStatus=capability_.status;
    const auto tracefsDenied=capability_.permission_denied;
    if (setupPerf()) return;
    if (!capability_.permission_denied && tracefsDenied) capability_.permission_denied=true;
    if (!tracefsStatus.empty() && capability_.status.find("不可用") != std::string::npos)
        capability_.status=tracefsStatus+"；perf "+capability_.status;
}

bool SchedulerSampler::setupTracefs() {
    capability_.backend = capability_.backend == "auto" ? "auto" : "tracefs";
    trace_root_ = findTraceRoot();
    if (trace_root_.empty()) {
        capability_.status = "tracefs 未挂载或 sched_switch 事件不可用";
        return false;
    }
    enable_path_ = trace_root_ + "/events/sched/sched_switch/enable";
    pipe_path_ = trace_root_ + "/trace_pipe";
    int enable = ::open(enable_path_.c_str(), O_RDONLY | O_CLOEXEC);
    char state = 0;
    const auto n = enable < 0 ? -1 : ::read(enable, &state, 1);
    if (enable >= 0) ::close(enable);
    const bool already = n == 1 && state == '1';
    if (!already) {
        enable = ::open(enable_path_.c_str(), O_WRONLY | O_CLOEXEC);
        if (enable < 0 || ::write(enable, "1", 1) != 1) {
            if (enable >= 0) ::close(enable);
            capability_.permission_denied = errno == EACCES || errno == EPERM;
            capability_.status = capability_.permission_denied ? "tracefs sched_switch 权限不足" : "无法启用 tracefs sched_switch";
            return false;
        }
        ::close(enable);
        enabled_by_us_ = true;
    }
    pipe_fd_ = ::open(pipe_path_.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (pipe_fd_ < 0) {
        capability_.permission_denied = errno == EACCES || errno == EPERM;
        capability_.status = capability_.permission_denied ? "tracefs trace_pipe 权限不足" : "无法打开 tracefs trace_pipe";
        if (enabled_by_us_) {
            int disable = ::open(enable_path_.c_str(), O_WRONLY | O_CLOEXEC);
            if (disable >= 0) { const auto ignored = ::write(disable, "0", 1); (void)ignored; ::close(disable); }
            enabled_by_us_ = false;
        }
        return false;
    }
    capability_.supported = true;
    capability_.status = "tracefs sched_switch 调度事件采集中";
    active_.resize(256);
    return true;
}

bool SchedulerSampler::setupPerf() {
    // The tracepoint ID is exposed by tracefs even when trace_pipe is not
    // readable. perf_event_open then consumes binary records from a ring.
    const auto root=findTraceRoot();
    if (root.empty()) {
        capability_.status="perf sched_switch tracepoint 不可用";
        return false;
    }
    const auto idPath=root+"/events/sched/sched_switch/id";
    const int idFd=::open(idPath.c_str(),O_RDONLY|O_CLOEXEC);
    char idText[64]{};
    const auto idBytes=idFd<0 ? -1 : ::read(idFd,idText,sizeof(idText)-1);
    const auto idErrno=idBytes<0 ? errno : 0;
    if (idFd>=0) ::close(idFd);
    uint64_t traceId=0;
    const auto idEnd=idBytes>0 ? idText+idBytes : idText;
    const auto idResult=idBytes>0 ? std::from_chars(idText,idEnd,traceId) : std::from_chars(idText,idText,traceId);
    if (idBytes<0) {
        capability_.permission_denied=idErrno==EACCES || idErrno==EPERM;
        capability_.status=capability_.permission_denied ? "perf sched_switch tracepoint 权限不足" : "无法读取 perf sched_switch tracepoint ID";
        return false;
    }
    if (idResult.ec!=std::errc{} || idResult.ptr==idText || traceId>std::numeric_limits<uint32_t>::max()) {
        capability_.status="无法解析 perf sched_switch tracepoint ID";
        return false;
    }
    const long online=sysconf(_SC_NPROCESSORS_ONLN);
    if (online<=0 || online>static_cast<long>(perf_max_cpus)) {
        capability_.status="无法确定 perf CPU 数量";
        return false;
    }
    const long page=sysconf(_SC_PAGESIZE);
    if (page<=0) {
        capability_.status="无法确定 perf 页大小";
        return false;
    }
    const size_t mapSize=static_cast<size_t>(page)*(perf_ring_pages+1);
    for (int cpu=0;cpu<online;++cpu) {
        perf_event_attr attr{};
        attr.type=PERF_TYPE_TRACEPOINT;
        attr.size=sizeof(attr);
        attr.config=traceId;
        attr.sample_period=1;
        attr.sample_type=PERF_SAMPLE_TID|PERF_SAMPLE_TIME|PERF_SAMPLE_CPU|PERF_SAMPLE_RAW;
        attr.wakeup_events=1;
        attr.disabled=1;
        attr.exclude_user=1;
        attr.exclude_hv=1;
        attr.use_clockid=1;
        attr.clockid=CLOCK_MONOTONIC;
        const int fd=static_cast<int>(perfEventOpen(&attr,-1,cpu,-1,0));
        if (fd<0) {
            capability_.permission_denied=errno==EACCES || errno==EPERM;
            capability_.status=capability_.permission_denied
                ? "perf sched_switch 权限不足"
                : errno==ENOSYS ? "内核不支持 perf_event_open"
                : "无法打开 perf sched_switch CPU "+std::to_string(cpu);
            closePerf();
            return false;
        }
        void *mapping=::mmap(nullptr,mapSize,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
        if (mapping==MAP_FAILED) {
            ::close(fd);
            capability_.permission_denied=errno==EACCES || errno==EPERM;
            capability_.status=capability_.permission_denied ? "perf ring 权限不足" : "无法映射 perf ring buffer";
            closePerf();
            return false;
        }
        auto *meta=static_cast<perf_event_mmap_page *>(mapping);
        if (!meta->data_offset || !meta->data_size || meta->data_offset<static_cast<uint64_t>(page) ||
            meta->data_offset>mapSize || meta->data_size>mapSize-meta->data_offset) {
            ::munmap(mapping,mapSize); ::close(fd);
            capability_.status="perf ring buffer 元数据无效";
            closePerf();
            return false;
        }
        perf_rings_.push_back({fd,mapping,mapSize,meta->data_offset,meta->data_size,static_cast<uint32_t>(cpu),{}});
    }
    for (const auto &ring:perf_rings_) {
        if (::ioctl(ring.fd,PERF_EVENT_IOC_RESET,0)<0 || ::ioctl(ring.fd,PERF_EVENT_IOC_ENABLE,0)<0) {
            capability_.permission_denied=errno==EACCES || errno==EPERM;
            capability_.status=capability_.permission_denied ? "perf 调度事件启用权限不足" : "无法启用 perf 调度事件";
            closePerf();
            return false;
        }
    }
    capability_.backend="perf";
    capability_.supported=true;
    capability_.permission_denied=false;
    capability_.status="perf sched_switch ring buffer 调度事件采集中 · CLOCK_MONOTONIC";
    return true;
}

void SchedulerSampler::close() {
    if (pipe_fd_ >= 0) ::close(pipe_fd_);
    pipe_fd_ = -1;
    if (enabled_by_us_ && !enable_path_.empty()) {
        const int disable = ::open(enable_path_.c_str(), O_WRONLY | O_CLOEXEC);
        if (disable >= 0) { const auto ignored = ::write(disable, "0", 1); (void)ignored; ::close(disable); }
    }
    enabled_by_us_ = false;
    closePerf();
}

void SchedulerSampler::closePerf() {
    for (auto &ring:perf_rings_) {
        if (ring.fd>=0) {
            ::ioctl(ring.fd,PERF_EVENT_IOC_DISABLE,0);
            ::close(ring.fd);
        }
        if (ring.mapping) ::munmap(ring.mapping,ring.mapping_size);
        ring.fd=-1;
        ring.mapping=nullptr;
    }
    perf_rings_.clear();
}

void SchedulerSampler::updateOverrun(SchedulerData &out) {
    if (trace_root_.empty()) return;
    uint64_t total = 0;
    const std::filesystem::path root = std::filesystem::path(trace_root_) / "per_cpu";
    std::error_code error;
    for (const auto &entry : std::filesystem::directory_iterator(root, error)) {
        if (error || !entry.is_directory()) continue;
        std::ifstream stats(entry.path() / "stats");
        std::string line;
        while (std::getline(stats, line)) {
            uint64_t value = 0;
            if (readCounter(line, "overrun:", value)) total += value;
        }
    }
    if (!have_overrun_) {
        last_overrun_ = total;
        have_overrun_ = true;
    } else if (total >= last_overrun_) {
        out.lost_events += total - last_overrun_;
        last_overrun_ = total;
    } else {
        last_overrun_ = total;
    }
}

void SchedulerSampler::drain(SchedulerData &out) {
    char bytes[64 * 1024];
    for (;;) {
        const auto n = ::read(pipe_fd_, bytes, sizeof bytes);
        if (n > 0) {
            pending_.append(bytes, static_cast<size_t>(n));
            if (pending_.size() > max_line * 2) {
                const auto cut = pending_.find('\n');
                if (cut == pending_.npos || cut > max_line) {
                    ++out.lost_events;
                    pending_.clear();
                }
            }
            size_t begin = 0;
            for (;;) {
                const auto end = pending_.find('\n', begin);
                if (end == pending_.npos) {
                    pending_.erase(0, begin);
                    break;
                }
                const auto line = std::string_view(pending_).substr(begin, end - begin);
                begin = end + 1;
                if (line.size() > max_line) { ++out.lost_events; continue; }
                if (line.find("sched_switch:") == line.npos) continue;
                SchedulerSwitch change;
                if (!parseTraceSwitchLine(line, change)) {
                    ++out.parse_errors;
                    continue;
                }
                ++out.events_seen;
                if (change.cpu < 0 || static_cast<size_t>(change.cpu) >= active_.size())
                    active_.resize(static_cast<size_t>(std::max(change.cpu + 1, 1)));
                auto &active = active_[static_cast<size_t>(change.cpu)];
                if (active.tid && change.timestamp_ns >= active.start_ns && out.events.size() < max_events) {
                    out.events.push_back({active.start_ns, change.timestamp_ns, active.tid, active.tid,
                                          static_cast<uint32_t>(change.cpu), active.comm, "running",
                                          "tracefs:sched_switch"});
                } else if (active.tid && change.timestamp_ns < active.start_ns) {
                    ++out.parse_errors;
                }
                active.start_ns = change.timestamp_ns;
                active.tid = change.next_pid;
                active.comm = std::move(change.next_comm);
            }
        } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
            break;
        } else {
            if (n < 0) ++out.lost_events;
            break;
        }
    }
    if (out.events.size() >= max_events) ++out.lost_events;
}

void SchedulerSampler::drainPerf(SchedulerData &out) {
    for (auto &ring:perf_rings_) {
        auto *meta=static_cast<perf_event_mmap_page *>(ring.mapping);
        const auto head=__atomic_load_n(&meta->data_head,__ATOMIC_ACQUIRE);
        auto tail=meta->data_tail;
        if (tail>head) {
            ++out.parse_errors;
            tail=head;
        }
        if (head-tail>ring.data_size) {
            // The metadata page confirms an overwrite, but does not expose
            // the number of records that were overwritten.
            ++out.lost_events;
            tail=head-ring.data_size;
        }
        const auto copy=[&](uint64_t position,void *destination,size_t size) {
            auto *data=static_cast<unsigned char *>(ring.mapping)+ring.data_offset;
            const auto offset=static_cast<size_t>(position % ring.data_size);
            const auto first=std::min(size,static_cast<size_t>(ring.data_size)-offset);
            std::memcpy(destination,data+offset,first);
            if (first<size) std::memcpy(static_cast<unsigned char *>(destination)+first,data,size-first);
        };
        while (tail<head) {
            perf_event_header header{};
            if (head-tail<sizeof(header)) { ++out.parse_errors; tail=head; break; }
            copy(tail,&header,sizeof(header));
            if (header.size<sizeof(header) || header.size>ring.data_size || header.size>head-tail) {
                ++out.parse_errors; tail=head; break;
            }
            std::vector<unsigned char> record(header.size);
            copy(tail,record.data(),record.size());
            tail+=header.size;
            if (header.type==PERF_RECORD_LOST) {
                uint64_t lost=0;
                const std::string_view recordView(reinterpret_cast<const char *>(record.data()), record.size());
                if (parsePerfLostRecord(recordView,lost)) out.lost_events+=lost;
                else ++out.parse_errors;
                continue;
            }
            if (header.type!=PERF_RECORD_SAMPLE) continue;
            const auto *payload=record.data()+sizeof(header);
            const size_t payloadSize=record.size()-sizeof(header);
            SchedulerSwitch change;
            if (!parsePerfSamplePayload(std::string_view(reinterpret_cast<const char *>(payload),payloadSize),ring.cpu,change)) {
                ++out.parse_errors;
                continue;
            }
            ++out.events_seen;
            auto &active=ring.active;
            if (active.tid && change.timestamp_ns>=active.start_ns && out.events.size()<max_events)
                out.events.push_back({active.start_ns,change.timestamp_ns,active.tid,active.tid,
                                      static_cast<uint32_t>(change.cpu),active.comm,"running","perf:sched_switch"});
            else if (active.tid && change.timestamp_ns<active.start_ns) ++out.parse_errors;
            active.start_ns=change.timestamp_ns;
            active.tid=change.next_pid;
            active.comm=std::move(change.next_comm);
        }
        __atomic_store_n(&meta->data_tail,tail,__ATOMIC_RELEASE);
        if (out.events.size()>=max_events) ++out.lost_events;
    }
}

SchedulerData SchedulerSampler::sample() {
    SchedulerData out = capability_;
    out.events.clear();
    out.lost_events = 0;
    out.parse_errors = 0;
    out.events_seen = 0;
    if (!capability_.supported) return out;
    if (!perf_rings_.empty()) drainPerf(out);
    else if (pipe_fd_ >= 0) {
        drain(out);
        updateOverrun(out);
    } else return out;
    if (!perf_rings_.empty() && out.events.size() > 1) {
        std::stable_sort(out.events.begin(),out.events.end(),[](const auto &left,const auto &right) {
            if (left.start_ns != right.start_ns) return left.start_ns < right.start_ns;
            if (left.end_ns != right.end_ns) return left.end_ns < right.end_ns;
            return left.cpu < right.cpu;
        });
    }
    lost_total_ += out.lost_events;
    parse_total_ += out.parse_errors;
    events_total_ += out.events_seen;
    out.lost_events = lost_total_;
    out.parse_errors = parse_total_;
    out.events_seen = events_total_;
    return out;
}

} // namespace embwave
