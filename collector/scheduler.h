#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace embwave {

enum class SchedulerMode { Off, Auto, Tracefs, Perf };

struct SchedulerSwitch {
    uint64_t timestamp_ns = 0;
    int cpu = -1;
    uint32_t prev_pid = 0;
    uint32_t next_pid = 0;
    std::string prev_comm;
    std::string next_comm;
    std::string prev_state;
};

struct SchedulerEvent {
    uint64_t start_ns = 0;
    uint64_t end_ns = 0;
    uint32_t pid = 0;
    uint32_t tid = 0;
    uint32_t cpu = 0;
    std::string comm;
    std::string state;
    std::string source;
};

struct SchedulerData {
    std::string backend;
    std::string status;
    bool supported = false;
    bool permission_denied = false;
    uint64_t lost_events = 0;
    uint64_t parse_errors = 0;
    uint64_t events_seen = 0;
    std::vector<SchedulerEvent> events;
};

// Parse one ftrace sched_switch text line. This is kept public so the parser
// can be tested without requiring tracefs or elevated privileges.
bool parseTraceSwitchLine(std::string_view line, SchedulerSwitch &out);

// Parse one PERF_SAMPLE_TID/TIME/CPU/RAW payload for a sched_switch tracepoint.
// This public helper is deterministic and can be tested with synthetic records.
bool parsePerfSamplePayload(std::string_view payload, uint32_t fallback_cpu, SchedulerSwitch &out);

// Decode the payload of a PERF_RECORD_LOST record. A zero kernel count is treated as one.
bool parsePerfLostRecord(std::string_view record, uint64_t &lost_count);

class SchedulerSampler {
public:
    explicit SchedulerSampler(SchedulerMode mode = SchedulerMode::Off);
    ~SchedulerSampler();
    SchedulerSampler(const SchedulerSampler &) = delete;
    SchedulerSampler &operator=(const SchedulerSampler &) = delete;

    SchedulerData sample();
    const SchedulerData &capability() const { return capability_; }

private:
    struct Active {
        uint64_t start_ns = 0;
        uint32_t tid = 0;
        std::string comm;
    };
    SchedulerData capability_;
    std::string trace_root_, pipe_path_, enable_path_;
    int pipe_fd_ = -1;
    bool enabled_by_us_ = false;
    std::string pending_;
    std::vector<Active> active_;
    struct PerfRing {
        int fd=-1;
        void *mapping=nullptr;
        size_t mapping_size=0;
        uint64_t data_offset=0;
        uint64_t data_size=0;
        uint32_t cpu=0;
        Active active;
    };
    std::vector<PerfRing> perf_rings_;
    uint64_t last_overrun_ = 0;
    bool have_overrun_ = false;
    uint64_t lost_total_ = 0, parse_total_ = 0, events_total_ = 0;

    void setup(SchedulerMode mode);
    bool setupTracefs();
    bool setupPerf();
    void close();
    void closePerf();
    void drain(SchedulerData &out);
    void drainPerf(SchedulerData &out);
    void updateOverrun(SchedulerData &out);
};

} // namespace embwave
