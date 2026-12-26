// Reproduce the active and retired process population of the WSL churn
// workload without keeping a Qt event loop, SSH, or a wall clock running.
#include "live_model.h"
#include "build_info.h"
#include "snapshot.pb.h"

#include <QElapsedTimer>
#include <cstdio>
#include <utility>
#ifdef Q_OS_WIN
#include <windows.h>
#include <psapi.h>
#endif

using namespace monitor;
using Frame = embwave::v1::Snapshot;

namespace {
constexpr int active = 500, changes = 8;
constexpr quint64 billion = 1'000'000'000;

Frame seed() {
    Frame f;
    f.set_schema_version(1);
    f.set_session_id("churn");
    f.set_interval_ms(1000);
    auto *host = f.mutable_host();
    host->set_hostname("churn");
    host->set_arch("x86_64");
    host->set_boot_id("boot");
    host->set_clock_ticks(100);
    host->set_page_size(4096);
    f.mutable_collector()->set_version(monitor::clientVersion);
    f.mutable_collector()->set_pid(1);
    f.mutable_collector()->set_sample_us(2000);
    f.mutable_collector()->set_rss_bytes(4096);
    f.set_cpu_complete(false);
    f.mutable_memory()->set_total_bytes(1ULL << 30);
    f.set_filesystems_complete(false);
    f.set_network_complete(false);
    f.set_processes_complete(true);
    f.set_skipped_processes(0);
    f.set_process_count(active);
    f.set_thread_count(active);
    f.mutable_process_diagnostics()->set_uid_missing(0);
    for (int pid = 1; pid <= active; ++pid) {
        auto *p = f.add_processes();
        p->set_pid(pid);
        p->set_ppid(0);
        p->set_name("worker");
        p->set_start_ticks(1);
        p->set_state("S");
        p->set_uid(1000);
        p->set_cpu_ticks(1);
        p->set_rss_bytes(4096);
        p->set_virt_bytes(8192);
        p->set_threads(1);
    }
    return f;
}

void report(int n, const Device &d, qsizetype points, qint64 elapsed) {
    std::printf("frames=%d rows=%lld points=%lld ms=%lld", n, static_cast<long long>(d.processes.size()),
                static_cast<long long>(points), static_cast<long long>(elapsed));
#ifdef Q_OS_WIN
    PROCESS_MEMORY_COUNTERS_EX mem{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&mem), sizeof(mem)))
        std::printf(" private_MiB=%.2f working_MiB=%.2f", mem.PrivateUsage / 1048576., mem.WorkingSetSize / 1048576.);
#endif
    std::puts("");
    std::fflush(stdout);
}
} // namespace

int main() {
    const int frames = qEnvironmentVariable("EMBWAVE_CHURN_FRAMES", "240").toInt();
    if (frames < 120 || frames > 200000) return 2;
    LiveModel model;
    model.setTracked({{"boot", 1, 1}});
    Device published, paused;
    Frame f = seed();
    QString error;
    QElapsedTimer timer;
    timer.start();
    for (int n = 1; n <= frames; ++n) {
        f.set_seq(n);
        f.set_monotonic_ns(n * billion);
        if (n > 1) {
            f.set_elapsed_ns(billion);
            for (int i = 0; i < changes; ++i) {
                const int slot = 1 + ((n - 2) * changes + i) % (active - 1);
                // Reuse PID numbers with fresh process identities.
                f.mutable_processes(slot)->set_start_ticks(n * 100);
            }
        }
        if (!model.apply(QByteArray::fromStdString(f.SerializeAsString()), "x86_64", {}, error,
                         1000, (n + 100) * billion)) {
            qCritical() << n << error;
            return 1;
        }
        // Force COW with both a current and a frozen UI snapshot.
        published = model.device();
        if (n % 60 == 1) paused = published;
        if (paused.sequence != quint64(n - (n-1)%60)) return 1;
        const qsizetype rows = active + std::min(60, n-1) * changes;
        qsizetype points = 0, exits = 0;
        for (const auto &p : std::as_const(published.processes)) {
            exits += p.exited;
            points += p.cpuHistory.size() + p.rssHistory.size() + p.threadHistory.size();
        }
        if (published.processes.size() != rows || exits != rows - active ||
            points != 3 * (rows * 61 + 540) || published.events.size() > 32 ||
            published.processEvents.size() > 128) {
            qCritical() << "retention mismatch" << n << rows << exits << points;
            return 1;
        }
        if (n == 120 || n == frames || n % 3600 == 0) report(n, published, points, timer.elapsed());
    }
    return 0;
}
