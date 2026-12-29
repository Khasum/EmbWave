#include "scheduler.h"
#include "sampler.h"

#include <iostream>

#define CHECK(expr) do { if (!(expr)) { std::cerr << "check failed at " << __LINE__ << ": " << #expr << '\n'; return 1; } } while (false)

int main() {
    using namespace embwave;
    SchedulerSwitch change;
    CHECK(parseTraceSwitchLine(" kworker/0:1-42  [003] .... 123.456789: sched_switch: prev_comm=worker prev_pid=42 prev_prio=120 prev_state=R ==> next_comm=idle next_pid=0 next_prio=120", change));
    CHECK(change.timestamp_ns == 123456789000ULL && change.cpu == 3);
    CHECK(change.prev_pid == 42 && change.next_pid == 0);
    CHECK(change.prev_comm == "worker" && change.next_comm == "idle" && change.prev_state == "R");
    CHECK(!parseTraceSwitchLine("not a scheduler event", change));

    const SchedulerSampler off(SchedulerMode::Off);
    CHECK(!off.capability().supported && off.capability().backend == "off");
    CHECK(off.capability().status.find("未启用") != std::string::npos);
    SchedulerSampler perf(SchedulerMode::Perf);
    CHECK(!perf.capability().supported && perf.capability().backend == "perf");
    CHECK(!perf.capability().status.empty());
    const auto sample=perf.sample();
    CHECK(sample.backend == "perf" && sample.events.empty());
    return 0;
}
