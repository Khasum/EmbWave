#include "build_info.h"
#include "snapshot.pb.h"
#include "live_model.h"

#include <QDebug>
#include <cmath>
#include <limits>

#define CHECK(expr) do { if (!(expr)) { qCritical() << #expr << "failed at" << __LINE__; return 1; } } while (false)

namespace {

using Frame = embwave::v1::Snapshot;
constexpr quint64 second = 1'000'000'000;

Frame frame(int seq, int t, const char *session = "A", const char *boot = "boot1") {
    Frame f;
    f.set_schema_version(1);
    f.set_session_id(session);
    f.set_seq(seq);
    f.set_interval_ms(1000);
    f.set_monotonic_ns(t * second);
    if (seq > 1) f.set_elapsed_ns(second);
    f.set_uptime_sec(t);
    auto *host = f.mutable_host();
    host->set_arch("aarch64");
    host->set_hostname("testbox");
    host->set_boot_id(boot);
    host->set_os("Linux");
    host->set_kernel("test-kernel");
    host->set_cpu_model("Cortex-A78AE");
    host->set_board("Test board");
    host->set_clock_ticks(100);
    host->set_page_size(4096);

    f.set_cpu_complete(true);
    for (double value : {0.1, 0.4, 0.2}) f.add_load(value);
    f.set_online_cpus(1);
    for (const auto *name : {"cpu", "cpu0"}) {
        auto *cpu = f.add_cpus();
        cpu->set_name(name);
        for (int i = 0; i < 8; ++i) {
            cpu->add_ticks(i == 0 ? seq * 10 : i == 3 ? seq * 90 : 0);
            if (seq > 1) cpu->add_pct(i == 0 ? 10 : i == 3 ? 90 : 0);
        }
        if (seq > 1) cpu->set_busy_pct(10);
    }
    auto *mem = f.mutable_memory();
    mem->set_total_bytes(8'000'000'000);
    mem->set_available_bytes(4'500'000'000);
    mem->set_used_bytes(3'500'000'000);
    mem->set_cached_bytes(1'250'000'000);

    f.set_network_complete(true);
    for (const auto *name : {"lo", "eth0", "eth1"}) {
        auto *nic = f.add_interfaces();
        nic->set_name(name);
        nic->set_ifindex(f.interfaces_size());
        nic->set_operstate("up");
        if (nic->name() == "lo") nic->add_addresses("127.0.0.1");
        if (nic->name() == "eth1") {
            nic->add_addresses("fe80::1");
            nic->add_addresses("192.0.2.2");
        }
        for (auto *io : {nic->mutable_rx(), nic->mutable_tx()}) {
            const quint64 rate = nic->name() == "lo" ? 0 : nic->name() == "eth0" ? 1250000 :
                                 io == nic->mutable_rx() ? 500000 : 375000000;
            io->set_bytes(rate * seq);
            io->set_packets(100 * seq);
            io->set_dropped(2);
            io->set_errors(1);
            if (seq > 1) io->set_bytes_per_sec(double(rate));
        }
    }
    f.set_filesystems_complete(false);
    auto *root = f.add_filesystems();
    root->set_mountpoint("/");
    root->set_type("ext4");
    root->set_total_bytes(16'000'000'000);
    root->set_used_bytes(3'250'000'000);
    root->set_available_bytes(12'000'000'000);
    root->set_used_pct(20.3125);
    auto *fs = f.add_filesystems();
    fs->set_mountpoint("/data");
    fs->set_error("not readable");
    f.set_filesystems_sample_ns(f.monotonic_ns());

    auto *self = f.mutable_collector();
    self->set_pid(42);
    self->set_version(monitor::clientVersion);
    self->set_sample_us(1750);
    self->set_skipped_intervals(4);
    self->set_dropped_snapshots(2);
    self->set_rss_bytes(1 << 22);
    if (seq > 1) self->set_cpu_pct(1);
    f.set_processes_complete(true);
    f.set_skipped_processes(0);
    for (int pid : {42, 46}) {
        auto *p = f.add_processes();
        p->set_pid(pid);
        p->set_ppid(1);
        p->set_start_ticks(pid == 42 ? 2000 : 2500);
        p->set_name(pid == 42 ? "embwave-collect" : "sensor");
        p->set_cpu_ticks(seq * (pid == 42 ? 1 : 125));
        if (seq > 1) p->set_cpu_pct(pid == 42 ? 1 : 125);
        p->set_state(pid == 42 ? "S" : "R");
        p->set_threads(2);
        p->set_rss_bytes(1 << 22);
        p->set_virt_bytes(1 << 24);
        if (pid == 46) p->set_uid(1000);
    }
    f.set_process_count(2);
    f.set_thread_count(4);
    return f;
}

void removeWorker(Frame &f, bool complete) {
    f.mutable_processes()->RemoveLast();
    f.set_process_count(1);
    f.set_thread_count(2);
    f.set_processes_complete(complete);
    f.set_skipped_processes(complete ? 0 : 1);
}

QByteArray bytes(const Frame &f) {
    return QByteArray::fromStdString(f.SerializeAsString());
}

} // namespace

int main() {
    {
        monitor::LiveModel live;
        const auto &snapshot = live.device();
        const auto &health = snapshot.processHealth;
        QString reason;
        auto send = [&](const Frame &f, quint64 now) {
            return live.apply(bytes(f), "aarch64", {}, reason, 1000, now);
        };
        auto first = frame(1, 100);
        first.mutable_process_diagnostics()->set_uid_missing(1);
        first.set_monotonic_raw_ns(73 * second);
        CHECK(send(first, second));
        CHECK(health.available && !health.incomplete && health.total.uidMissing == 1);
        CHECK(snapshot.rawNs == 73 * second && !snapshot.timing.device.count);
        auto partial = frame(2, 101);
        removeWorker(partial, false);
        auto *diag = partial.mutable_process_diagnostics();
        diag->set_uid_missing(1);
        diag->set_vanished(1);
        diag->set_denied(std::numeric_limits<quint64>::max());
        CHECK(!send(partial, 2 * second));
        CHECK(!health.incomplete && health.total.uidMissing == 1 && !snapshot.timing.device.count);
        diag->clear_denied();
        CHECK(send(partial, 2 * second + 17'000'000));
        CHECK(health.incomplete == 1 && health.current.vanished == 1 && health.lastIncomplete.isValid());
        CHECK(snapshot.processes.size() == 2 && snapshot.processes.last().uncertain);
        CHECK(snapshot.timing.device.meanMs == 1000 && snapshot.timing.arrival.p95Ms == 17);
        CHECK(snapshot.rawNs == 0 && snapshot.deviceNs == 101 * second);
        auto recovered = frame(3, 102);
        recovered.mutable_processes(0)->set_exe_path("");
        auto *metadata = recovered.mutable_process_diagnostics();
        metadata->set_uid_missing(1);
        CHECK(!send(recovered, 3 * second));
        metadata->set_path_missing(1);
        metadata->set_scan_failed(true);
        CHECK(!send(recovered, 3 * second));
        metadata->clear_scan_failed();
        CHECK(send(recovered, 3 * second));
        CHECK(health.current.vanished == 0 && health.total.vanished == 1 && health.skipped == 1);
        CHECK(health.total.pathMissing == 1 && health.total.uidMissing == 3 && health.incomplete == 1);
        CHECK(snapshot.processesComplete && !snapshot.processes.last().uncertain);
        auto older = frame(4, 103);
        removeWorker(older, false);
        CHECK(send(older, 4 * second));
        CHECK(!health.available && health.unknown == 1 && health.incomplete == 2);
        live.disconnected();
        auto system = frame(1, 145, "system");
        system.clear_processes();
        system.set_process_count(0);
        system.set_thread_count(0);
        system.set_processes_complete(false);
        system.mutable_process_diagnostics()->set_disabled(true);
        CHECK(send(system, 5 * second));
        CHECK(health.disabled && !health.incomplete && !health.unknown && !health.total.uidMissing);
        CHECK(!snapshot.timing.device.count && !snapshot.timing.arrivalGaps);
    }
    monitor::LiveModel model;
    const auto &d = model.device();
    QString error;
    const auto apply = [&](const Frame &f, QString preferred = {}) {
        return model.apply(bytes(f), "aarch64", preferred, error);
    };
    CHECK(!d.online && d.live);
    CHECK(!model.apply("bad data", "aarch64", {}, error) && !error.isEmpty());
    CHECK(!model.apply(QByteArray(16 * 1024 * 1024 + 1, '0'), "aarch64", {}, error));
    CHECK(!model.apply(bytes(frame(1, 100)), "x86_64", {}, error));
    CHECK(!apply(frame(2, 100)));
    CHECK(apply(frame(1, 100)) && error.isEmpty());
    CHECK(d.online && d.processesComplete && d.sequence == 1 && d.collectorPid == 42);
    CHECK(d.name == "testbox" && d.os == "Linux" && d.uptime == "00:01:40");
    CHECK(d.kernel == "test-kernel" && d.cpuModel == "Cortex-A78AE" && d.board == "Test board");
    CHECK(d.lastSample.isValid() && d.onlineCpus == 1 && d.cpuComplete && d.cpuPct.isEmpty());
    CHECK(d.load.size() == 3 && d.load.at(1) == 0.4 && d.processCount == 2 && d.threadCount == 4);
    CHECK(d.events.isEmpty() && !d.processes.at(1).fresh && d.processes.at(1).runtimeSeconds == 75);
    CHECK(d.interfaceName == "eth1" && d.ip == "192.0.2.2" && std::isnan(d.tx));
    CHECK(d.memoryGB == 3.5 && d.totalGB == 8 && d.sampleMs == 1.75);
    CHECK(d.collectorMiB == 4 && std::isnan(d.collectorCpu) && d.payloadBytes > 0);
    CHECK(d.skippedIntervals == 4 && d.droppedSnapshots == 2);
    CHECK(d.availableGB == 4.5 && d.cachedGB == 1.25 && std::isnan(d.swapTotalGB));
    CHECK(d.volumes.size() == 2 && d.volumes[0].usedGB == 3.25 && std::isnan(d.volumes[1].totalGB));
    CHECK(d.volumes[0].type == "ext4" && d.volumes[0].availableGB == 12 && d.volumes[0].usedPct == 20.3125);
    CHECK(!d.filesystemsComplete && d.volumes[1].error == "not readable" && std::isnan(d.volumes[1].usedPct));
    CHECK(d.cpuHistory.size() == 61 && std::isnan(d.cpu) && std::isnan(d.corePeaks.first()));
    CHECK(d.coreHistories.size() == 1 && d.coreHistories.value("cpu0").size() == 61);
    CHECK(std::isnan(d.coreHistories.value("cpu0").last()));
    CHECK(std::isnan(d.processes[1].cpu) && d.processes[1].rssMiB == 4);
    CHECK(!d.supportsPaths && d.processes[1].path.isEmpty());
    CHECK(d.processes[1].threadHistory.size() == 61 && d.processes[1].threadHistory.last() == 2);
    CHECK(d.processes[1].firstSeen == d.lastSample && d.processes[1].lastSeen == d.lastSample);
    auto next = frame(2, 101);
    next.mutable_memory()->set_swap_total_bytes(0);
    next.mutable_memory()->set_swap_free_bytes(0);
    next.mutable_memory()->set_swap_used_bytes(0);
    auto *scheduler = next.mutable_scheduler();
    scheduler->set_backend("tracefs");
    scheduler->set_supported(true);
    scheduler->set_events_seen(3);
    scheduler->set_lost_events(1);
    scheduler->set_parse_errors(0);
    scheduler->set_status("tracefs sched_switch 调度事件采集中");
    auto *run = scheduler->add_events();
    run->set_start_ns(100'000'000'000ULL);
    run->set_end_ns(100'000'010'000ULL);
    run->set_pid(41);
    run->set_tid(42);
    run->set_cpu(2);
    run->set_comm("worker");
    run->set_state("running");
    run->set_source("tracefs:sched_switch");
    CHECK(apply(next));
    CHECK(d.swapTotalGB == 0 && d.swapFreeGB == 0 && d.swapUsedGB == 0);
    CHECK(d.cpu == 10 && d.rx == 0.5 && d.tx == 375 && d.corePeaks.first() == 10);
    CHECK(d.coreNames.first() == "cpu0" && d.coreCurrent.first() == 10 && d.cpuPct.size() == 8);
    CHECK(d.coreHistories.value("cpu0").last() == d.coreCurrent.first());
    CHECK(d.cpuPct.at(0) == 10 && d.cpuPct.at(3) == 90);
    CHECK(d.networkComplete && d.networks.size() == 3 && d.autoInterface == "eth1");
    const auto eth1 = d.networks.value("eth1");
    CHECK(eth1.ifindex == 3 && eth1.state == "up" && eth1.addresses.size() == 2);
    CHECK(eth1.tx.bytes == 750'000'000 && eth1.tx.packets == 200 &&
          eth1.tx.errors == 1 && eth1.tx.dropped == 2 && eth1.tx.rate == 375);
    // Switching sources uses each interface's existing history. It does not
    // affect another consumer of the same snapshot or require a new frame.
    auto display = d;
    monitor::selectInterface(display, "eth0");
    CHECK(display.txHistory.last() == 1.25 && display.rx == 1.25 && d.tx == 375);
    monitor::selectInterface(display, "lo");
    CHECK(display.ip == "127.0.0.1" && display.tx == 0 && display.rxHistory.last() == 0);
    monitor::selectInterface(display, {});
    CHECK(display.tx == d.tx && display.interfaceName == d.interfaceName && display.ip == d.ip);
    CHECK(d.processes[1].cpu == 125 && d.processes[1].user == "1000");
    CHECK(d.scheduler.supported && d.scheduler.backend == "tracefs");
    CHECK(d.scheduler.eventsSeen == 3 && d.scheduler.lostEvents == 1);
    CHECK(d.scheduler.events.size() == 1 && d.scheduler.events.first().tid == 42);
    CHECK(d.scheduler.events.first().startNs == 100'000'000'000ULL);

    // Invalid frames do not disturb the previous instance or the next valid baseline.
    CHECK(!apply(frame(2, 101)));
    CHECK(!apply(frame(3, 102, "B")));
    CHECK(!apply(frame(3, 102, "A", "boot2")));
    CHECK(!apply(frame(3, 100)));
    CHECK(!apply(frame(3, 105)));
    CHECK(!apply(frame(4, 102)));
    const auto rejected = [&](auto change) {
        auto bad = frame(3, 102);
        change(bad);
        return !apply(bad) && !error.isEmpty() && d.online && d.sequence == 2 && d.tx == 375;
    };
    CHECK(rejected([](Frame &f) { f.set_schema_version(99); }));
    CHECK(rejected([](Frame &f) { f.mutable_host()->set_page_size(0); }));
    CHECK(rejected([](Frame &f) { f.mutable_collector()->set_pid(9000); }));
    CHECK(rejected([](Frame &f) { f.mutable_collector()->set_version("0.0.1"); }));
    CHECK(rejected([](Frame &f) { f.set_process_count(10); }));
    CHECK(rejected([](Frame &f) { f.set_thread_count(10); }));
    CHECK(rejected([](Frame &f) { f.mutable_processes(1)->set_pid(42); }));
    CHECK(rejected([](Frame &f) { f.mutable_cpus(1)->set_busy_pct(110); }));
    CHECK(rejected([](Frame &f) { f.mutable_memory()->set_used_bytes(0); }));
    CHECK(rejected([](Frame &f) { f.mutable_memory()->set_swap_used_bytes(1234); }));
    CHECK(rejected([](Frame &f) { f.set_load(0, -0.1); }));
    CHECK(rejected([](Frame &f) { f.add_load(5); }));
    CHECK(rejected([](Frame &f) { f.mutable_filesystems(0)->set_used_pct(101); }));
    CHECK(rejected([](Frame &f) { f.mutable_interfaces(1)->mutable_tx()->set_bytes_per_sec(-1); }));
    CHECK(rejected([](Frame &f) { f.mutable_processes(1)->set_cpu_pct(std::numeric_limits<double>::infinity()); }));
    CHECK(rejected([](Frame &f) { f.mutable_processes(1)->set_exe_path(std::string(12286, 'a')); }));
    CHECK(rejected([](Frame &f) {
        auto *s = f.mutable_scheduler();
        s->set_supported(false);
        auto *e = s->add_events();
        e->set_start_ns(20);
        e->set_end_ns(21);
    }));
    CHECK(rejected([](Frame &f) {
        auto *s = f.mutable_scheduler();
        s->set_supported(true);
        auto *e = s->add_events();
        e->set_start_ns(21);
        e->set_end_ns(20);
    }));

    auto partial = frame(3, 102);
    removeWorker(partial, false);
    CHECK(apply(partial, "gone"));
    CHECK(!d.processesComplete && d.processes.size() == 2 && d.processes[1].uncertain);
    CHECK(d.processCount == 1 && d.threadCount == 2 && std::isnan(d.swapTotalGB));
    CHECK(!d.processes[1].exited && std::isnan(d.processes[1].cpuHistory.last()) && d.events.isEmpty());
    CHECK(std::isnan(d.processes[1].threadHistory.last()) && d.processEvents.isEmpty());
    CHECK(d.interfaceName == "gone" && !d.interfaces.contains("gone") && std::isnan(d.rx));
    CHECK(apply(frame(4, 103), "eth0"));
    CHECK(!d.processes[1].uncertain && d.events.isEmpty() && d.interfaceName == "eth0");
    CHECK(d.rxHistory[59] == 1.25 && d.rxHistory[60] == 1.25);

    auto reuse = frame(5, 104);
    reuse.mutable_processes(1)->set_start_ticks(10400);
    reuse.mutable_processes(1)->clear_cpu_pct();
    CHECK(apply(reuse));
    CHECK(d.processes.size() == 3 && d.processes[1].fresh && d.processes[2].exited);
    CHECK(d.processes[1].started == 10400 && d.processes[2].started == 2500);
    CHECK(std::isnan(d.processes[1].rssHistory[59]) && d.processes[2].rssHistory.last() == 4);
    CHECK(d.events.size() == 2);
    CHECK(d.processEvents.size() == 2 && d.processEvents.first().key == d.processes[2].key());
    CHECK(d.processEvents.last().key == d.processes[1].key() && !d.processEvents.last().exited);
    CHECK(d.processes[2].exitedAt == d.lastSample && d.processes[2].exitReason == "已退出");
    CHECK(d.processes[1].key() != d.processes[2].key());

    const auto lastSample = d.lastSample;
    const auto frozen = d;
    model.disconnected();
    model.disconnected();
    CHECK(!d.online && std::isnan(d.memoryHistory.last()) && !d.processes[1].exited);
    CHECK(d.lastSample == lastSample && d.memoryGB == 3.5 && d.cpu == 10 && d.tx == 375);
    CHECK(std::isnan(d.txHistory.last()) && std::isnan(d.networks.value("eth0").rx.history.last()));
    CHECK(std::isnan(d.coreHistories.value("cpu0").last()) && frozen.coreHistories.value("cpu0").last() == 10);
    CHECK(!apply(frame(1, 110, "A")));
    auto reconnected = frame(1, 110, "B");
    removeWorker(reconnected, true);
    CHECK(apply(reconnected));
    CHECK(d.online && d.events.size() == 2 && d.processes.size() == 2);
    CHECK(std::isnan(d.tx) && std::isnan(d.txHistory[59]) && d.txHistory[54] == 375);
    CHECK(std::isnan(d.coreHistories.value("cpu0")[59]) && d.coreHistories.value("cpu0")[54] == 10);
    CHECK(std::isnan(d.memoryHistory[59]) && d.memoryHistory[54] == 3.5);
    CHECK(std::isnan(d.processes[0].rssHistory[59]) && d.processes[0].rssHistory[54] == 4);
    auto later = frame(2, 171, "B");
    later.set_elapsed_ns(61 * second);
    removeWorker(later, true);
    CHECK(apply(later));
    CHECK(d.processes.size() == 1 && std::isnan(d.memoryHistory[59]));
    const auto collectorBeforeBoot = d.processes.first();
    model.disconnected();
    CHECK(apply(frame(1, 100, "C", "boot2")));
    CHECK(d.bootId == "boot2" && std::isnan(d.memoryHistory[59]));
    // A reboot can create a different process with the same PID and start tick.
    CHECK(d.processes.size() == 3 && d.processes.last().exited);
    CHECK(d.processes.last().key() == collectorBeforeBoot.key() && d.processes.last().bootId == "boot1");
    CHECK(d.processes.last().lastSeen == collectorBeforeBoot.lastSeen && d.processes.last().cpuHistory.last() == 1);
    CHECK(d.processEvents.first().action == "设备重启" && d.processEvents.first().key == collectorBeforeBoot.key());
    CHECK(d.processes.first().pid == collectorBeforeBoot.pid && d.processes.first().started == collectorBeforeBoot.started);
    CHECK(d.processes.first().key() != collectorBeforeBoot.key() && !d.processes.first().fresh);
    CHECK(std::isnan(d.processes.first().threadHistory[59]));
    CHECK(std::isnan(d.coreHistories.value("cpu0")[59]) && std::isnan(d.corePeaks.first()));

    monitor::LiveModel x86;
    auto pc = frame(1, 200, "X", "");
    pc.mutable_host()->set_arch("x86_64");
    CHECK(x86.apply(bytes(pc), "x86_64", {}, error));
    const auto beforeReconnect = x86.device().processes.first().key();
    x86.disconnected();
    pc.set_session_id("Y");
    pc.set_monotonic_ns(205 * second);
    CHECK(x86.apply(bytes(pc), "x86_64", {}, error));
    CHECK(std::isnan(x86.device().memoryHistory[55]));
    CHECK(beforeReconnect.bootId == "X" && x86.device().processes.first().key().bootId == "Y");

    // A reset on RX alone does not invalidate TX; names, addresses and traffic
    // ordering cannot cause a jump to another link when the selected NIC vanishes.
    monitor::LiveModel links;
    const auto &net = links.device();
    CHECK(links.apply(bytes(frame(1, 100)), "aarch64", {}, error));
    CHECK(links.apply(bytes(frame(2, 101)), "aarch64", {}, error));
    auto reset = frame(3, 102);
    reset.mutable_interfaces(2)->mutable_rx()->set_bytes(0);
    reset.mutable_interfaces(2)->mutable_rx()->set_bytes_per_sec(1e18);
    reset.mutable_cpus(1)->set_busy_pct(6);
    reset.mutable_cpus(1)->set_pct(0, 6);
    reset.mutable_cpus(1)->set_pct(3, 94);
    CHECK(links.apply(bytes(reset), "aarch64", {}, error));
    CHECK(std::isnan(net.rx) && net.tx == 375 && net.coreCurrent.first() == 6 && net.corePeaks.first() == 10);
    CHECK(net.coreHistories.value("cpu0")[59] == 10 && net.coreHistories.value("cpu0").last() == 6);
    auto missing = frame(4, 103);
    missing.mutable_interfaces()->RemoveLast();
    missing.set_network_complete(false);
    CHECK(links.apply(bytes(missing), "aarch64", {}, error));
    CHECK(net.interfaceName == "eth1" && !net.interfaces.contains("eth1") && !net.networkComplete);
    CHECK(std::isnan(net.tx) && std::isnan(net.txHistory[60]) && net.txHistory[59] == 375);
    CHECK(links.apply(bytes(frame(5, 104)), "aarch64", "eth1", error));
    CHECK(net.preferredInterface == "eth1" && std::isnan(net.tx) && net.txHistory[58] == 375);
    CHECK(links.apply(bytes(frame(6, 105)), "aarch64", "eth1", error));
    CHECK(net.tx == 375 && net.rx == 0.5);
    auto replaced = frame(7, 106);
    replaced.mutable_interfaces(2)->set_ifindex(15);
    CHECK(links.apply(bytes(replaced), "aarch64", "eth1", error));
    CHECK(std::isnan(net.tx) && std::isnan(net.txHistory[59]));
    links.disconnected();
    auto renamed = frame(1, 110, "new");
    renamed.mutable_host()->set_hostname("different-host");
    CHECK(links.apply(bytes(renamed), "aarch64", {}, error));
    CHECK(std::isnan(net.memoryHistory[56]) && net.hostname == "different-host");

    // A new sampling period requires a new session and a fresh one-minute
    // buffer. Skipped periods insert exactly one gap per missing sample.
    monitor::LiveModel periods;
    const auto &timeline = periods.device();
    auto unsupported = frame(1, 100);
    unsupported.set_interval_ms(750);
    CHECK(!periods.apply(bytes(unsupported), "aarch64", {}, error, 750));
    int base = 100;
    for (int interval : {500, 1000, 2000, 5000}) {
        const auto sample = [&](int seq, int ticks) {
            auto f = frame(seq, base, "interval");
            f.set_session_id(std::to_string(interval));
            f.set_interval_ms(interval);
            const quint64 periodNs = interval * 1'000'000ULL;
            f.set_monotonic_ns(base * second + ticks * periodNs);
            if (seq > 1) f.set_elapsed_ns((seq == 2 ? 1 : 2) * periodNs);
            return f;
        };
        const int points = 60'000 / interval + 1;
        CHECK(!periods.apply(bytes(sample(1, 0)), "aarch64", {}, error, interval == 500 ? 1000 : 500));
        CHECK(periods.apply(bytes(sample(1, 0)), "aarch64", {}, error, interval));
        CHECK(timeline.intervalMs == interval && timeline.cpuHistory.size() == points);
        CHECK(timeline.coreHistories.value("cpu0").size() == points);
        CHECK(timeline.processes[0].rssHistory.size() == points && timeline.txHistory.size() == points);
        CHECK(std::isnan(timeline.memoryHistory[points - 2]) && std::isnan(timeline.rx));
        CHECK(periods.apply(bytes(sample(2, 1)), "aarch64", {}, error, interval));
        CHECK(periods.apply(bytes(sample(3, 3)), "aarch64", {}, error, interval));
        CHECK(timeline.txHistory[points - 3] == 375 && std::isnan(timeline.txHistory[points - 2]));
        CHECK(timeline.txHistory.last() == 375 && timeline.memoryHistory[points - 4] == 3.5);
        CHECK(std::isnan(timeline.processes[1].rssHistory[points - 2]));
        CHECK(std::isnan(timeline.processes[1].threadHistory[points - 2]));
        CHECK(std::isnan(timeline.coreHistories.value("cpu0")[points - 2]));
        CHECK(timeline.coreHistories.value("cpu0")[points - 3] == 10);
        periods.setTracked({timeline.processes[1].key()});
        auto extended = sample(4, 4);
        extended.set_elapsed_ns(interval * 1'000'000ULL);
        CHECK(periods.apply(bytes(extended), "aarch64", {}, error, interval));
        CHECK(timeline.processes[1].threadHistory.size() == 600'000 / interval + 1);
        CHECK(timeline.processes[0].threadHistory.size() == points);
        // Fill and roll past ten minutes at each supported cadence. Values
        // encode the sequence so a shifted window cannot pass a size check.
        const int retained = 600'000 / interval + 1;
        const auto tick = [&](int seq) {
            auto next = sample(seq, seq);
            next.set_elapsed_ns(interval * 1'000'000ULL);
            next.mutable_processes(1)->set_rss_bytes(quint64(seq) * 1048576);
            return periods.apply(bytes(next), "aarch64", {}, error, interval);
        };
        for (int seq = 5; seq <= retained + 7; ++seq) CHECK(tick(seq));
        const auto &full = timeline.processes[1].rssHistory;
        CHECK(full.size() == retained && full.first() == 8 && full.last() == retained + 7);
        periods.setTracked({});
        CHECK(tick(retained + 8));
        const auto &shortened = timeline.processes[1].rssHistory;
        CHECK(shortened.size() == points && shortened.first() == retained + 9 - points);
        CHECK(shortened.last() == retained + 8);
        periods.disconnected();
        base += 20;
    }

    // AT-05/06: both workers have the same name. Selecting one after 45 s
    // must retain its pre-selection history and leave the other at 60 s.
    monitor::LiveModel history;
    const auto &board = history.device();
    const auto submit = [&](const Frame &f) { return history.apply(bytes(f), "aarch64", {}, error); };
    auto pair = [](int seq) {
        auto f = frame(seq, 99 + seq);
        f.mutable_collector()->set_supports_paths(true);
        auto twin = f.processes(1);
        twin.set_pid(47);
        twin.set_start_ticks(10000);
        twin.set_state("I");
        twin.set_threads(3);
        if (seq == 2) twin.clear_cpu_pct();
        *f.add_processes() = twin;
        f.set_process_count(3);
        f.set_thread_count(7);
        return f;
    };
    CHECK(submit(frame(1, 100)));
    CHECK(submit(pair(2)));
    const auto key = board.processes[2].key();
    CHECK(board.supportsPaths && board.processes[2].fresh && board.processes[2].state == "空闲");
    CHECK(board.processes[2].name == board.processes[1].name && board.processes[1].key() != key);
    CHECK(board.processEvents.size() == 1 && board.processEvents.first().key == key);
    CHECK(board.processEvents.first().time == board.processes[2].firstSeen);
    for (int seq = 3; seq <= 47; ++seq) CHECK(submit(pair(seq)));
    const auto shortSeries = board.processes[2];
    CHECK(!shortSeries.fresh && shortSeries.historySeconds == 60 && shortSeries.threadHistory.size() == 61);
    CHECK(std::isnan(shortSeries.threadHistory[14]) && shortSeries.threadHistory[15] == 3);
    CHECK(std::isnan(shortSeries.cpuHistory[15]) && shortSeries.cpuHistory[16] == 125);
    history.setTracked({key});
    auto subscribed = pair(48);
    subscribed.mutable_processes(2)->set_exe_path("/opt/acquire");
    subscribed.mutable_processes(2)->set_threads(4);
    subscribed.set_thread_count(8);
    CHECK(submit(subscribed));
    const auto longSeries = board.processes[2];
    CHECK(longSeries.path == "/opt/acquire" && longSeries.historySeconds == 600);
    CHECK(longSeries.cpuHistory.size() == 601 && longSeries.rssHistory.size() == 601);
    CHECK(longSeries.threadHistory.size() == 601 && longSeries.threadHistory[600] == 4);
    CHECK(longSeries.threadHistory[599] == 3 && longSeries.threadHistory[554] == 3);
    CHECK(std::isnan(longSeries.rssHistory[553]) && longSeries.rssHistory[554] == 4);
    CHECK(board.processes[1].threadHistory.size() == 61 && board.processes[1].path.isEmpty());
    CHECK(shortSeries.threadHistory.last() == 3 && shortSeries.threadHistory.size() == 61);

    // A missing field leaves the cached path intact. An explicit empty field
    // means the selected executable was not readable on this sample.
    CHECK(submit(pair(49)) && board.processes[2].path == "/opt/acquire");
    auto restricted = pair(50);
    restricted.mutable_processes(2)->set_exe_path("");
    CHECK(submit(restricted) && board.processes[2].path.isEmpty());
    auto resumed = pair(51);
    resumed.mutable_processes(2)->set_exe_path("/opt/acquire");
    CHECK(submit(resumed));
    auto exec = pair(52);
    exec.mutable_processes(2)->set_name("new-image");
    CHECK(submit(exec) && board.processes[2].path.isEmpty() && board.processes[2].key() == key);
    resumed = pair(53);
    resumed.mutable_processes(2)->set_exe_path("/opt/sensor");
    CHECK(submit(resumed));
    const auto lastSeen = board.processes[2].lastSeen;

    // Incomplete scans are holes, not exits. The first complete absence
    // freezes the last observed instance, including its executable path.
    auto incomplete = frame(54, 153);
    incomplete.set_processes_complete(false);
    incomplete.set_skipped_processes(1);
    CHECK(submit(incomplete) && board.processEvents.size() == 1);
    CHECK(board.processes.last().uncertain && board.processes.last().lastSeen == lastSeen);
    CHECK(submit(frame(55, 154)) && board.processEvents.size() == 2);
    const auto retired = board.processes.last();
    CHECK(retired.exited && retired.exitedAt == board.lastSample && retired.lastSeen == lastSeen);
    CHECK(retired.path == "/opt/sensor" && retired.cpuHistory.last() == 125);
    CHECK(retired.rssHistory.last() == 4 && retired.threadHistory.last() == 3);
    CHECK(board.processEvents.first().exited && board.processEvents.first().key == key);
    history.setTracked({});
    auto restarted = pair(56);
    restarted.mutable_processes(2)->set_start_ticks(15500);
    restarted.mutable_processes(2)->clear_cpu_pct();
    CHECK(submit(restarted));
    CHECK(board.processes.size() == 4 && board.processes.last().key() == key);
    CHECK(board.processes[2].key() != key && board.processes[2].fresh);
    CHECK(board.processes[2].path.isEmpty() && std::isnan(board.processes[2].threadHistory[59]));
    auto aging = frame(57, 213);
    aging.set_elapsed_ns(58 * second);
    CHECK(submit(aging) && board.processes.last().key() == key);
    CHECK(board.processes.last().exitedAt == retired.exitedAt && board.processes.last().historySeconds == 600);
    CHECK(board.processes.last().cpuHistory.last() == retired.cpuHistory.last());
    CHECK(submit(frame(58, 214)) && board.processes.size() == 3);
    for (const auto &p : board.processes) CHECK(p.key() != key);

    // A gap larger than a minute clears short histories but still occupies
    // its true duration on the extended history. Reconnect invalidates paths.
    const auto watched = board.processes.first().key();
    history.setTracked({watched});
    auto beforeGap = frame(59, 215);
    beforeGap.mutable_processes(0)->set_exe_path("/tmp/collector");
    CHECK(submit(beforeGap));
    history.disconnected();
    CHECK(submit(frame(1, 305, "reconnected")));
    CHECK(board.processes.first().key() == watched && board.processes.first().path.isEmpty());
    CHECK(board.processes.first().threadHistory.size() == 601 && board.processes.first().threadHistory[510] == 2);
    CHECK(std::isnan(board.processes.first().threadHistory[511]) && std::isnan(board.processes.first().threadHistory[599]));
    CHECK(std::isnan(board.processes[1].threadHistory[59]));
    history.setTracked({});
    CHECK(submit(frame(2, 306, "reconnected")));
    CHECK(board.processes.first().historySeconds == 60 && board.processes.first().threadHistory.size() == 61);
    CHECK(board.processes.first().threadHistory[59] == 2 && std::isnan(board.processes.first().threadHistory[58]));

    // A partial first scan cannot validate a cached path for an absent PID.
    // Its return on a later scan should neither restore the path nor emit
    // spurious lifecycle events. Losing boot identity then ends continuity.
    auto cached = frame(3, 307, "reconnected");
    cached.mutable_processes(1)->set_exe_path("/opt/old");
    CHECK(submit(cached));
    const auto known = board.processes[1].key();
    const auto eventCount = board.processEvents.size();
    history.disconnected();
    auto limited = frame(1, 309, "retry");
    removeWorker(limited, false);
    CHECK(submit(limited));
    CHECK(board.processes[1].uncertain && board.processes[1].path.isEmpty());
    CHECK(submit(frame(2, 310, "retry")));
    CHECK(board.processes[1].key() == known && board.processes[1].path.isEmpty());
    CHECK(!board.processes[1].uncertain && board.processEvents.size() == eventCount);
    history.disconnected();
    CHECK(submit(frame(1, 315, "unknown-boot", "")));
    CHECK(board.processes[1].key() != known && board.processes[1].bootId == "unknown-boot");
    CHECK(std::isnan(board.processes[1].threadHistory[59]) && board.processEvents.isEmpty());
    return 0;
}
