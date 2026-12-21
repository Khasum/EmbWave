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
    host->set_clock_ticks(100);
    host->set_page_size(4096);

    f.set_cpu_complete(true);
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

    f.set_network_complete(true);
    for (const auto *name : {"lo", "eth0", "eth1"}) {
        auto *nic = f.add_interfaces();
        nic->set_name(name);
        nic->set_operstate("up");
        if (nic->name() == "lo") nic->add_addresses("127.0.0.1");
        if (nic->name() == "eth1") {
            nic->add_addresses("fe80::1");
            nic->add_addresses("192.0.2.2");
        }
        for (auto *io : {nic->mutable_rx(), nic->mutable_tx()}) {
            const quint64 rate = io == nic->mutable_rx() ? 500000 : 375000000;
            io->set_bytes(rate * seq);
            io->set_packets(1);
            io->set_dropped(0);
            io->set_errors(0);
            if (seq > 1) io->set_bytes_per_sec(double(rate));
        }
    }
    f.set_filesystems_complete(false);
    auto *root = f.add_filesystems();
    root->set_mountpoint("/");
    root->set_total_bytes(16'000'000'000);
    root->set_used_bytes(3'250'000'000);
    auto *fs = f.add_filesystems();
    fs->set_mountpoint("/data");
    fs->set_error("not readable");
    f.set_filesystems_sample_ns(f.monotonic_ns());

    auto *self = f.mutable_collector();
    self->set_pid(42);
    self->set_version("0.1.0");
    self->set_sample_us(1750);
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
    CHECK(d.events.isEmpty() && !d.processes.at(1).fresh && d.processes.at(1).runtimeSeconds == 75);
    CHECK(d.interfaceName == "eth1" && d.ip == "192.0.2.2" && std::isnan(d.tx));
    CHECK(d.memoryGB == 3.5 && d.totalGB == 8 && d.sampleMs == 1.75);
    CHECK(d.volumes.size() == 2 && d.volumes[0].usedGB == 3.25 && std::isnan(d.volumes[1].totalGB));
    CHECK(d.cpuHistory.size() == 61 && std::isnan(d.cpu) && std::isnan(d.corePeaks.first()));
    CHECK(std::isnan(d.processes[1].cpu) && d.processes[1].rssMiB == 4);
    CHECK(apply(frame(2, 101)));
    CHECK(d.cpu == 10 && d.rx == 0.5 && d.tx == 375 && d.corePeaks.first() == 10);
    CHECK(d.processes[1].cpu == 125 && d.processes[1].user == "1000");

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
    CHECK(rejected([](Frame &f) { f.mutable_interfaces(1)->mutable_tx()->set_bytes_per_sec(-1); }));
    CHECK(rejected([](Frame &f) { f.mutable_processes(1)->set_cpu_pct(std::numeric_limits<double>::infinity()); }));

    auto partial = frame(3, 102);
    removeWorker(partial, false);
    CHECK(apply(partial, "gone"));
    CHECK(!d.processesComplete && d.processes.size() == 2 && d.processes[1].uncertain);
    CHECK(!d.processes[1].exited && std::isnan(d.processes[1].cpuHistory.last()) && d.events.isEmpty());
    CHECK(d.interfaceName == "gone" && !d.interfaces.contains("gone") && std::isnan(d.rx));
    CHECK(apply(frame(4, 103), "eth0"));
    CHECK(!d.processes[1].uncertain && d.events.isEmpty() && d.interfaceName == "eth0");
    CHECK(std::isnan(d.rxHistory[59]) && d.rxHistory[60] == 0.5);

    auto reuse = frame(5, 104);
    reuse.mutable_processes(1)->set_start_ticks(10400);
    reuse.mutable_processes(1)->clear_cpu_pct();
    CHECK(apply(reuse));
    CHECK(d.processes.size() == 3 && d.processes[1].fresh && d.processes[2].exited);
    CHECK(d.processes[1].started == 10400 && d.processes[2].started == 2500);
    CHECK(std::isnan(d.processes[1].rssHistory[59]) && d.processes[2].rssHistory.last() == 4);
    CHECK(d.events.size() == 2);

    model.disconnected();
    model.disconnected();
    CHECK(!d.online && std::isnan(d.memoryHistory.last()) && !d.processes[1].exited);
    CHECK(!apply(frame(1, 110, "A")));
    auto reconnected = frame(1, 110, "B");
    removeWorker(reconnected, true);
    CHECK(apply(reconnected));
    CHECK(d.online && d.events.size() == 2 && d.processes.size() == 2);
    CHECK(std::isnan(d.memoryHistory[59]) && d.memoryHistory[54] == 3.5);
    CHECK(std::isnan(d.processes[0].rssHistory[59]) && d.processes[0].rssHistory[54] == 4);
    auto later = frame(2, 171, "B");
    later.set_elapsed_ns(61 * second);
    removeWorker(later, true);
    CHECK(apply(later));
    CHECK(d.processes.size() == 1 && std::isnan(d.memoryHistory[59]));
    model.disconnected();
    CHECK(apply(frame(1, 100, "C", "boot2")));
    CHECK(d.bootId == "boot2" && d.events.isEmpty() && std::isnan(d.memoryHistory[59]));

    monitor::LiveModel x86;
    auto pc = frame(1, 200, "X", "");
    pc.mutable_host()->set_arch("x86_64");
    CHECK(x86.apply(bytes(pc), "x86_64", {}, error));
    x86.disconnected();
    pc.set_session_id("Y");
    pc.set_monotonic_ns(205 * second);
    CHECK(x86.apply(bytes(pc), "x86_64", {}, error));
    CHECK(std::isnan(x86.device().memoryHistory[55]));
    return 0;
}
