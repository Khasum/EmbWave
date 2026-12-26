// Accelerated model test. Each call submits one 1 Hz sample, without sleeping.
// Logical device clocks include additional injected outages and boot resets.
#include "build_info.h"
#include "snapshot.pb.h"
#include "live_model.h"

#include <QDebug>
#include <QElapsedTimer>
#include <algorithm>
#include <cmath>
#include <string>

namespace {
constexpr quint64 second = 1'000'000'000;
constexpr int framesPerDevice = 86'400;
using Frame = embwave::v1::Snapshot;

const monitor::Process *find(const monitor::Device &d, const monitor::ProcessKey &id) {
    for (const auto &p : d.processes)
        if (p.key() == id) return &p;
    return nullptr;
}

bool onlyLatest(const QVector<double> &series) {
    return !series.isEmpty() && std::isfinite(series.last()) &&
           std::all_of(series.cbegin(), series.cend() - 1, [](double x) { return std::isnan(x); });
}

struct Board {
    explicit Board(int skew)
        : offset(skew), arch(skew ? "x86_64" : "aarch64"), tx(skew ? 200 : 375),
          uptime(skew ? 370'000 : 1'000) {}

    const int offset;
    const char *arch;
    const int tx;
    quint64 uptime, seq = 0, workerStart = 0, collectorStart = 0;
    std::string session, boot;
    monitor::ProcessKey tracked, retired;
    monitor::LiveModel model;

    // Encode the frame index in the RSS to detect shifted or stale windows.
    int rss(int index) const { return 8 + (index + offset) % 1024; }

    Frame snapshot(int index, int dt, bool partial, bool replaced) const {
        Frame f;
        f.set_schema_version(1);
        f.set_session_id(session);
        f.set_seq(seq);
        f.set_interval_ms(1000);
        f.set_monotonic_ns(uptime * second);
        if (seq > 1) f.set_elapsed_ns(dt * second);
        f.set_uptime_sec(double(uptime));
        auto *host = f.mutable_host();
        host->set_hostname(arch);
        host->set_arch(arch);
        host->set_boot_id(boot);
        host->set_clock_ticks(100);
        host->set_page_size(4096);

        f.set_cpu_complete(true);
        f.set_online_cpus(1);
        for (const auto *name : {"cpu", "cpu0"}) {
            auto *cpu = f.add_cpus();
            cpu->set_name(name);
            for (int i = 0; i < 8; ++i) {
                const int value = i == 0 ? 25 : i == 3 ? 75 : 0;
                cpu->add_ticks(uptime * value);
                if (seq > 1) cpu->add_pct(value);
            }
            if (seq > 1) cpu->set_busy_pct(25);
        }
        auto *mem = f.mutable_memory();
        mem->set_total_bytes(8'000'000'000);
        mem->set_available_bytes(5'000'000'000);
        mem->set_used_bytes(3'000'000'000);
        f.set_filesystems_complete(true);
        f.set_network_complete(!partial);
        if (!partial) {
            auto *nic = f.add_interfaces();
            nic->set_name("eth0");
            nic->set_ifindex(2);
            nic->set_operstate("up");
            for (auto *io : {nic->mutable_rx(), nic->mutable_tx()}) {
                const int rate = io == nic->mutable_tx() ? tx * 1'000'000 : 500'000;
                io->set_bytes(uptime * rate);
                io->set_packets(uptime * 1000);
                io->set_errors(0);
                io->set_dropped(0);
                if (seq > 1) io->set_bytes_per_sec(rate);
            }
        }

        auto *self = f.mutable_collector();
        self->set_pid(42);
        self->set_version(monitor::clientVersion);
        self->set_sample_us(1000);
        self->set_rss_bytes(4 << 20);
        if (seq > 1) self->set_cpu_pct(1);
        const auto add = [&](int pid, quint64 started, int mib, bool fresh) {
            auto *p = f.add_processes();
            p->set_pid(pid);
            p->set_ppid(1);
            p->set_name(pid == 42 ? "collector" : "sensor");
            p->set_start_ticks(started);
            p->set_cpu_ticks(uptime - started / 100);
            if (seq > 1 && !fresh) p->set_cpu_pct(1);
            p->set_threads(1);
            p->set_state("S");
            p->set_rss_bytes(quint64(mib) << 20);
            p->set_virt_bytes(quint64(2048) << 20);
        };
        add(42, collectorStart, 4, false);
        add(43, workerStart, 2, replaced);
        if (!partial) add(44, 500, rss(index), false);
        f.set_processes_complete(!partial);
        f.set_skipped_processes(partial ? 1 : 0);
        f.set_process_count(f.processes_size());
        f.set_thread_count(f.processes_size());
        return f;
    }

    bool advance(int index) {
        QString error;
#define CHECK(expr) do { if (!(expr)) { \
    qCritical() << arch << "frame" << index << "line" << __LINE__ << #expr << error; \
    return false; } } while (false)

        const auto &d = model.device();
        const int tick = index + offset;
        const int phase = tick % 1800;
        const bool partial = phase == 53 || phase == 54;
        const bool reconnect = phase == 307;
        const int sinceBoot = tick % 21'600 - 1663;
        const bool reboot = sinceBoot == 0;
        const int dt = reconnect ? 5 : phase == 733 ? 1200 : 1;
        if (reconnect || reboot) {
            model.disconnected();
            model.disconnected(); // duplicate disconnect notifications must be harmless
            CHECK(!d.online && std::isnan(d.memoryHistory.last()));
            const auto *old = find(d, tracked);
            CHECK(old && old->uncertain && !old->exited);
        }
        if (reboot) {
            retired = tracked;
            uptime = offset ? 90 : 30;
        } else uptime += dt;
        if (!index || reboot) {
            boot = std::string(arch) + "-" + std::to_string(index);
            tracked = {QString::fromStdString(boot), 44, 500};
            model.setTracked({tracked});
        }
        if (!index || reboot || reconnect) {
            session = "session-" + std::to_string(index);
            collectorStart = uptime * 100;
            seq = 0;
        }
        const auto previousWorker = workerStart;
        const bool replaced = !index || reboot || phase % 10 == 0;
        if (replaced) workerStart = uptime * 100;
        ++seq;
        const auto f = snapshot(index, dt, partial, replaced);
        const auto bytes = QByteArray::fromStdString(f.SerializeAsString());
        CHECK(model.apply(bytes, arch, "eth0", error));
        if (phase == 1308) {
            CHECK(!model.apply(bytes, arch, "eth0", error) && !error.isEmpty());
            CHECK(d.memoryHistory.last() == 3);
        }

        CHECK(d.online && d.sequence == seq && d.arch == arch && d.bootId == tracked.bootId);
        CHECK(d.cpuHistory.size() == 61 && d.memoryHistory.size() == 61);
        CHECK(d.coreHistories.size() == 1 && d.coreHistories.cbegin().value().size() == 61);
        CHECK(d.networks.size() == 1 && d.txHistory.size() == 61 && d.rxHistory.size() == 61);
        CHECK(d.processesComplete == !partial && d.networkComplete == !partial);
        CHECK(seq == 1 ? std::isnan(d.cpu) : d.cpu == 25);
        CHECK(seq == 1 || partial || phase == 55 ? std::isnan(d.tx) : d.tx == tx);
        // Normally there are three current rows and up to six rotated workers.
        // Reboot retires three more. The transition uses host wall time, almost
        // zero in replay, so a seventh rotation can share the 60 s window.
        const bool bootOverlap = sinceBoot >= 0 && sinceBoot < 60;
        CHECK(d.processes.size() <= (bootOverlap ? 13 : 9));
        CHECK(std::count_if(d.processes.cbegin(), d.processes.cend(),
                            [](const auto &row) { return !row.exited; }) == 3);
        CHECK(d.events.size() <= 32 && d.processEvents.size() <= 128);
        CHECK(d.processes.first().rssHistory.size() == 61);
        const auto *p = find(d, tracked);
        CHECK(p && !p->exited && p->uncertain == partial);
        CHECK(p->rssHistory.size() == 601 && p->cpuHistory.size() == 601 && p->threadHistory.size() == 601);
        const auto &series = p->rssHistory;
        CHECK(partial ? std::isnan(series.last()) : series.last() == rss(index));
        if (phase == 55) {
            CHECK(std::isnan(series[599]) && std::isnan(series[598]) && series[597] == rss(index - 3));
            CHECK(!p->fresh);
        }
        if (reconnect) {
            CHECK(series[595] == rss(index - 1) && std::isnan(series[596]) && std::isnan(series[599]));
            CHECK(d.memoryHistory[55] == 3 && std::isnan(d.memoryHistory[56]));
        }
        if (phase == 733 || reboot) {
            CHECK(onlyLatest(series) && onlyLatest(d.memoryHistory));
            CHECK(phase != 733 || d.processes.size() == 3);
        }
        if (phase == 1600) {
            CHECK(series.first() == rss(index - 600) && series[599] == rss(index - 1));
            CHECK(d.txHistory.first() == tx && d.processEvents.size() == 128 && d.events.size() == 32);
        }
        if (index && replaced && !reboot) {
            const auto *old = find(d, {tracked.bootId, 43, qint64(previousWorker)});
            CHECK(old && old->exited && old->rssHistory.last() == 2);
            CHECK(d.processes[1].fresh && std::isnan(d.processes[1].rssHistory[59]));
        }
        if (!retired.bootId.isEmpty()) {
            const auto *old = find(d, retired);
            if (bootOverlap) {
                CHECK(old && old->exited && old->rssHistory.last() == rss(index - sinceBoot - 1));
            } else {
                CHECK(!old);
                for (const auto &row : d.processes) CHECK(row.bootId == tracked.bootId);
                retired = {};
            }
        }
        return true;
#undef CHECK
    }
};
} // namespace

int main() {
    QElapsedTimer timer;
    timer.start();
    Board arm(0), x86(900);
    for (int i = 0; i < framesPerDevice; ++i)
        if (!arm.advance(i) || !x86.advance(i)) return 1;
    qInfo() << "Accelerated replay: 2 devices x" << framesPerDevice << "accepted frames at 1 Hz in"
            << timer.elapsed() << "ms";
    return 0;
}
