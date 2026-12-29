#include "snapshot.pb.h"
#include "live_model.h"
#include "build_info.h"
#include "sample_period.h"

#include <QSet>
#include <QTime>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <utility>

namespace monitor {
namespace {
namespace wire = embwave::v1;
constexpr double gap = std::numeric_limits<double>::quiet_NaN();
constexpr quint64 second = 1'000'000'000;
constexpr int maxProcesses = 32768;

bool validRate(double value) { return std::isfinite(value) && value >= 0; }
bool validPct(double value) { return validRate(value) && value <= 100.000001; }

QString displayText(const std::string &s) {
    auto result = QString::fromStdString(s);
    for (auto &ch : result)
        if (!ch.isPrint() && !ch.isSurrogate()) ch = QChar::ReplacementCharacter;
    return result;
}

bool validProcesses(const wire::Snapshot &f) {
    if (!f.has_processes_complete() || !f.has_skipped_processes() ||
        !f.has_process_count() || !f.has_thread_count() ||
        f.process_count() != quint64(f.processes_size()) || f.processes_size() > maxProcesses)
        return false;
    quint64 threads = 0, uidMissing = 0, pathMissing = 0;
    QSet<quint32> seen;
    const auto &self = f.collector();
    for (const auto &p : f.processes()) {
        if (!p.pid() || p.pid() > INT_MAX || seen.contains(p.pid()) ||
            !p.has_ppid() || p.ppid() > INT_MAX || !p.has_name() || p.name().size() > 256 ||
            p.exe_path().size() > 4095 * 3 || // maximum after replacing invalid UTF-8 bytes
            p.state().size() != 1 || !p.has_start_ticks() || p.start_ticks() > quint64(INT64_MAX) ||
            !p.has_threads() || p.threads() > INT_MAX || !p.has_cpu_ticks() ||
            !p.has_rss_bytes() || p.rss_bytes() % f.host().page_size() || !p.has_virt_bytes() ||
            (p.has_cpu_pct() && (!validRate(p.cpu_pct()) || f.seq() == 1)))
            return false;
        if (self.pid() == p.pid() &&
            (!self.has_rss_bytes() || p.rss_bytes() != self.rss_bytes() ||
             p.has_cpu_pct() != self.has_cpu_pct() || p.cpu_pct() != self.cpu_pct()))
            return false;
        seen.insert(p.pid());
        threads += p.threads();
        uidMissing += !p.has_uid();
        pathMissing += p.has_exe_path() && p.exe_path().empty();
    }
    if (f.has_process_diagnostics()) {
        const auto &c = f.process_diagnostics();
        // Bound each term before subtracting so a malformed uint64 sum
        // cannot wrap into an apparently consistent count.
        quint64 remaining = f.skipped_processes();
        for (const auto count : {c.vanished(), c.denied(), c.read_error(),
                                 c.malformed(), c.capped(), c.duplicate()}) {
            if (count > remaining) return false;
            remaining -= count;
        }
        if (remaining || c.uid_missing() != uidMissing || c.path_missing() != pathMissing ||
            c.self_missing() != (!c.disabled() && !seen.contains(self.pid())) ||
            (c.disabled() && (c.scan_failed() || f.process_count() || f.skipped_processes())) ||
            f.processes_complete() != !(c.disabled() || c.scan_failed() || c.self_missing() ||
                                        f.skipped_processes())) return false;
    }
    return threads == f.thread_count() &&
           (!f.processes_complete() || (!f.skipped_processes() && seen.contains(self.pid())));
}

void updateProcessHealth(Device &d, const wire::Snapshot &f) {
    auto &h = d.processHealth;
    if (f.seq() == 1) h = {};
    const auto &c = f.process_diagnostics();
    h.available = f.has_process_diagnostics();
    h.disabled = c.disabled();
    h.current = {c.vanished(), c.denied(), c.read_error(), c.malformed(), c.capped(),
                 c.duplicate(), c.uid_missing(), c.path_missing(), c.scan_failed(), c.self_missing()};
    h.total.add(h.current);
    if (!f.processes_complete() && !h.disabled) {
        h.lastIncomplete = d.lastSample;
        ++h.incomplete;
        h.unknown += !h.available;
        h.skipped += f.skipped_processes();
    }
}

bool validSystem(const wire::Snapshot &f) {
    const auto &m = f.memory();
    if (!f.has_cpu_complete() || !f.has_network_complete() || !f.has_filesystems_complete() ||
        !f.has_memory() || f.cpus_size() > 4097 || f.online_cpus() > 4096 || f.interfaces_size() > 4096 ||
        (f.load_size() != 0 && f.load_size() != 3) ||
        !std::all_of(f.load().begin(), f.load().end(), validRate) ||
        f.filesystems_size() > 4096 || f.filesystems_sample_ns() > f.monotonic_ns() ||
        (f.has_uptime_sec() && (!validRate(f.uptime_sec()) || f.uptime_sec() > 1e12)) ||
        (m.has_swap_used_bytes() && (!m.has_swap_total_bytes() || !m.has_swap_free_bytes() ||
            m.swap_free_bytes() > m.swap_total_bytes() ||
            m.swap_used_bytes() != m.swap_total_bytes() - m.swap_free_bytes())) ||
        (m.has_used_bytes() && (!m.has_total_bytes() || !m.has_available_bytes() ||
            m.available_bytes() > m.total_bytes() || m.used_bytes() != m.total_bytes() - m.available_bytes())))
        return false;
    QSet<QString> names;
    for (const auto &c : f.cpus()) {
        const auto name = QString::fromStdString(c.name());
        if (!name.startsWith("cpu") || name.size() > 16 || names.contains(name) ||
            c.ticks_size() != 8 || (c.has_busy_pct() && (!validPct(c.busy_pct()) || f.seq() == 1)) ||
            c.pct_size() != (c.has_busy_pct() ? 8 : 0) ||
            !std::all_of(c.pct().begin(), c.pct().end(), validPct))
            return false;
        names.insert(name);
    }
    if (f.cpu_complete() && (!names.contains("cpu") || !f.online_cpus() ||
                            f.online_cpus() != quint32(f.cpus_size() - 1)))
        return false;
    names.clear();
    for (const auto &nic : f.interfaces()) {
        const auto name = displayText(nic.name());
        if (name.isEmpty() || name.size() > 64 || names.contains(name) || nic.operstate().size() > 64)
            return false;
        names.insert(name);
        for (const auto *io : {&nic.rx(), &nic.tx()}) {
            if (!io->has_bytes() || !io->has_packets() || !io->has_errors() || !io->has_dropped() ||
                (io->has_bytes_per_sec() && (!validRate(io->bytes_per_sec()) || f.seq() == 1)))
                return false;
        }
    }
    for (const auto &fs : f.filesystems()) {
        if (fs.mountpoint().empty() || fs.mountpoint().size() > 16384 ||
            (fs.has_used_pct() && !validPct(fs.used_pct())) ||
            (fs.error().empty() && (!fs.has_used_bytes() || !fs.has_total_bytes() ||
                                   fs.used_bytes() > fs.total_bytes() ||
                                   fs.available_bytes() > fs.total_bytes())))
            return false;
    }
    return true;
}

bool validScheduler(const wire::Snapshot &f) {
    if (!f.has_scheduler()) return true; // M14.2 and older collectors
    const auto &s=f.scheduler();
    if (s.backend().size()>64 || s.status().size()>1024 || s.events_size()>200000 ||
        (!s.supported() && s.events_size())) return false;
    for (const auto &e:s.events()) {
        if (!e.has_start_ns() || !e.has_end_ns() || e.end_ns()<e.start_ns() ||
            e.pid()>INT_MAX || e.tid()>INT_MAX || e.cpu()>4096 ||
            e.comm().size()>256 || e.state().size()>64 || e.source().size()>128)
            return false;
    }
    return true;
}

// Use elapsed target time rather than the number of received frames. Holes
// remain visible even when the collector skipped intervals or reconnected.
struct SampleWindow {
    int intervalMs, steps = 1;
    int pointCount() const { return 60'000 / intervalMs + 1; }

    void push(QVector<double> &history, double value) const {
        const int points = pointCount();
        if (history.size() != points || steps >= points) {
            history.fill(gap, points);
        } else {
            std::move(history.begin() + steps, history.end(), history.begin());
            std::fill(history.end() - steps, history.end(), gap);
        }
        history.last() = value;
    }
};

void updateCounters(NetworkCounters &out, const wire::Counters &in, const SampleWindow &window,
                    bool continuous) {
    // Counters can restart separately per direction. A reset must not put
    // even a very large but finite rate on the chart.
    const bool valid = continuous && in.has_bytes_per_sec() && in.bytes() >= out.bytes &&
                       in.packets() >= out.packets && in.errors() >= out.errors &&
                       in.dropped() >= out.dropped;
    out.rate = valid ? in.bytes_per_sec() / 1e6 : gap;
    out.bytes = in.bytes();
    out.packets = in.packets();
    out.errors = in.errors();
    out.dropped = in.dropped();
    window.push(out.history, out.rate);
}

void updateNetwork(Device &d, const wire::Snapshot &f, const QString &preferred,
                   const SampleWindow &window) {
    QHash<QString, NetworkInterface> previous;
    previous.swap(d.networks);
    d.networks.reserve(f.interfaces_size());
    const QSet<QString> previousNames(d.interfaces.cbegin(), d.interfaces.cend());
    d.interfaces.clear();
    int best = -1;
    const bool autoSelect = d.autoInterface.isEmpty();
    for (const auto &nic : f.interfaces()) {
        const auto name = displayText(nic.name());
        const auto state = displayText(nic.operstate());
        d.interfaces.append(name);
        if (autoSelect) {
            const int priority = (name != "lo" ? 8 : 0) + (state == "up" ? 4 : 0) +
                                 (nic.addresses_size() ? 2 : 0);
            if (priority > best) {
                d.autoInterface = name;
                best = priority;
            }
        }
        auto entry = previous.take(name);
        if (entry.ifindex != nic.ifindex()) entry = {}; // same name, different NIC
        const bool continuous = previousNames.contains(name) && !entry.rx.history.isEmpty() &&
                                entry.state == state;
        entry.ifindex = nic.ifindex();
        entry.state = state;
        entry.addresses.clear();
        for (const auto &address : nic.addresses()) entry.addresses.append(displayText(address));
        updateCounters(entry.rx, nic.rx(), window, continuous);
        updateCounters(entry.tx, nic.tx(), window, continuous);
        d.networks.insert(name, std::move(entry));
    }
    // Keep a vanished interface's curve until the last point rolls out. Always
    // prioritize currently reported interfaces and cap churn on virtual links.
    for (auto it = previous.begin(); it != previous.end() && d.networks.size() < 4096; ++it) {
        auto &entry = it.value();
        entry.state.clear();
        entry.addresses.clear();
        entry.rx.rate = entry.tx.rate = gap;
        window.push(entry.rx.history, gap);
        window.push(entry.tx.history, gap);
        if (std::any_of(entry.rx.history.cbegin(), entry.rx.history.cend(), validRate) ||
            std::any_of(entry.tx.history.cbegin(), entry.tx.history.cend(), validRate))
            d.networks.insert(it.key(), std::move(entry));
    }
    selectInterface(d, preferred);
}

QString stateName(char state) {
    switch (state) {
    case 'R': return "运行";
    case 'S': return "休眠";
    case 'I': return "空闲";
    case 'D': return "不可中断";
    case 'T': return "停止";
    case 't': return "跟踪停止";
    case 'P': return "停放";
    case 'W': return "唤醒";
    case 'Z': return "僵尸";
    case 'X': case 'x': return "终止";
    default: return "未知";
    }
}

} // namespace

LiveModel::LiveModel() {
    device_.live = true;
    device_.online = false;
    device_.processesComplete = false;
    device_.cpu = device_.rx = device_.tx = device_.memoryGB = device_.totalGB = gap;
}

void LiveModel::disconnected() {
    if (!device_.online) return;
    device_.online = false;
    device_.processesComplete = false;
    haveProcessBaseline_ = false;
    // Preserve last readings alongside their timestamp for the offline row.
    const SampleWindow window{device_.intervalMs};
    window.push(device_.cpuHistory, gap);
    window.push(device_.memoryHistory, gap);
    for (auto &nic : device_.networks) {
        window.push(nic.rx.history, gap);
        window.push(nic.tx.history, gap);
    }
    selectInterface(device_, device_.preferredInterface);
    for (int i = 0; i < device_.coreNames.size(); ++i) {
        auto &history = device_.coreHistories[device_.coreNames.at(i)];
        window.push(history, gap);
        device_.corePeaks[i] = corePeak(history);
    }
    for (auto &p : device_.processes) {
        if (p.exited) continue;
        p.fresh = false;
        p.uncertain = true;
        p.sample(device_.intervalMs, 1, false, p.historySeconds > 60);
    }
}

quint64 LiveModel::receiptTimeNs() {
    using namespace std::chrono;
    return quint64(duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count());
}

bool LiveModel::apply(const QByteArray &payload, const QString &expectedArch,
                      const QString &preferredInterface, QString &error, int expectedIntervalMs,
                      quint64 receivedNs) {
    if (!receivedNs) receivedNs = receiptTimeNs();
    error.clear();
    auto fail = [&](const QString &reason) { error = reason; return false; };
    wire::Snapshot f;
    if (payload.isEmpty() || payload.size() > 16 * 1024 * 1024 ||
        !f.ParseFromArray(payload.constData(), int(payload.size())))
        return fail("快照长度或 Protobuf 格式无效");
    const auto &host = f.host();
    const auto &self = f.collector();
    if (f.schema_version() != 1 || self.version() != clientVersion ||
        !validInterval(expectedIntervalMs) || f.interval_ms() != quint32(expectedIntervalMs))
        return fail("快照协议、采集器版本或采样周期不匹配");
    if ((expectedArch != "aarch64" && expectedArch != "x86_64") ||
        QString::fromStdString(host.arch()) != expectedArch)
        return fail("采集器架构与 SSH 探测结果不一致");
    if (!host.clock_ticks() || !host.page_size() || host.hostname().empty() ||
        host.hostname().size() > 256 || host.boot_id().size() > 128 ||
        !self.pid() || self.pid() > INT_MAX || !self.has_sample_us() ||
        !validRate(self.cpu_pct()) || !f.monotonic_ns() ||
        f.session_id().empty() || f.session_id().size() > 128)
        return fail("主机信息、采集器身份或时钟参数无效");
    auto &d = device_;
    const auto session = QString::fromStdString(f.session_id());
    const auto boot = QString::fromStdString(host.boot_id());
    const auto hostname = displayText(host.hostname());
    const bool first = !d.online;
    if (first) {
        if (f.seq() != 1 || f.has_elapsed_ns() || session == d.sessionId || self.has_cpu_pct())
            return fail("新会话缺少有效的首帧");
    } else {
        if (session != d.sessionId || boot != d.bootId || hostname != d.hostname ||
            expectedIntervalMs != d.intervalMs ||
            expectedArch != d.arch || self.pid() != quint32(d.collectorPid) ||
            clockTicks_ != host.clock_ticks() || pageSize_ != host.page_size())
            return fail("采集会话或主机身份发生变化");
        if (f.seq() != d.sequence + 1 || f.monotonic_ns() <= sampleNs_ ||
            f.elapsed_ns() != f.monotonic_ns() - sampleNs_)
            return fail("快照序号或采样时间不连续");
    }
    if (!validProcesses(f) || !validSystem(f) || !validScheduler(f))
        return fail("快照指标或计数不一致");

    const auto observed = QDateTime::currentDateTime();
    const bool newBoot = first && !boot.isEmpty() && !d.bootId.isEmpty() && boot != d.bootId;
    if (sampleNs_) {
        // Device monotonic clocks cannot be compared across reboots. Charge
        // already retired rows for the time the PC spent waiting for the board.
        if (newBoot || f.monotonic_ns() <= sampleNs_)
            retentionNs_ += quint64(std::max<qint64>(0, d.lastSample.msecsTo(observed))) * 1'000'000;
        else
            retentionNs_ += f.monotonic_ns() - sampleNs_;
    }
    if (first && (boot.isEmpty() || boot != d.bootId || f.monotonic_ns() <= sampleNs_ ||
                  hostname != d.hostname || expectedArch != d.arch || expectedIntervalMs != d.intervalMs ||
                  host.clock_ticks() != clockTicks_ || host.page_size() != pageSize_)) {
        auto previous = std::move(d);
        d = Device{};
        d.live = true;
        sampleNs_ = 0;
        haveProcessBaseline_ = false;
        if (newBoot) {
            // Preserve an independently addressable read-only segment. A boot
            // change is known, but the actual time of each task's exit is not.
            d.processes = std::move(previous.processes);
            d.processEvents = std::move(previous.processEvents);
            d.events = std::move(previous.events);
            for (auto &p : d.processes) {
                if (p.exited) continue;
                p.finish(observed, "设备重启");
                absentSince_.insert(p.key(), retentionNs_);
                d.recordProcessEvent(p, observed, p.exitReason);
            }
        } else {
            absentSince_.clear();
        }
    }
    SampleWindow window{expectedIntervalMs};
    if (sampleNs_) {
        const quint64 periodNs = expectedIntervalMs * 1'000'000ULL;
        const auto delta = quint64(f.monotonic_ns()) - sampleNs_;
        const auto rounded = delta / periodNs + (delta % periodNs >= periodNs / 2);
        // disconnected() already appended one explicit gap.
        const int points = 600'000 / expectedIntervalMs + 1; // also used by extended process windows
        window.steps = std::clamp(int(std::min<quint64>(rounded, points + 1)) - int(first), 1, points);
    }
    sampleNs_ = f.monotonic_ns();
    clockTicks_ = host.clock_ticks();
    pageSize_ = host.page_size();
    d.online = true;
    d.intervalMs = expectedIntervalMs;
    d.lastSample = observed;
    d.arch = expectedArch;
    d.bootId = boot;
    d.hostname = d.name = hostname;
    d.os = displayText(host.has_os() ? host.os() : host.kernel());
    d.kernel = displayText(host.kernel());
    d.cpuModel = displayText(host.cpu_model());
    d.board = displayText(host.board());
    d.cpuComplete = f.cpu_complete();
    d.networkComplete = f.network_complete();
    d.filesystemsComplete = f.filesystems_complete();
    d.onlineCpus = int(f.online_cpus());
    d.processCount = f.process_count();
    d.threadCount = f.thread_count();
    d.load = QVector<double>(f.load().begin(), f.load().end());
    d.sessionId = session;
    d.collectorVersion = QString::fromStdString(self.version());
    d.collectorPid = int(self.pid());
    d.supportsPaths = self.supports_paths();
    d.sequence = f.seq();
    d.sampleMs = self.sample_us() / 1000.;
    d.collectorCpu = self.has_cpu_pct() ? self.cpu_pct() : gap;
    d.collectorMiB = self.has_rss_bytes() ? self.rss_bytes() / 1048576. : gap;
    d.skippedIntervals = self.skipped_intervals();
    d.droppedSnapshots = self.dropped_snapshots();
    d.skippedProcesses = f.skipped_processes();
    d.payloadBytes = payload.size();
    d.deviceNs = f.monotonic_ns();
    d.receivedNs = receivedNs;
    d.rawNs = f.monotonic_raw_ns();
    d.timing = timing_.observe(d.deviceNs, receivedNs, d.intervalMs, d.skippedIntervals, first, d.rawNs);
    d.scheduler = {};
    if (f.has_scheduler()) {
        const auto &s=f.scheduler();
        d.scheduler.backend=displayText(s.backend());
        d.scheduler.status=displayText(s.status());
        d.scheduler.supported=s.supported();
        d.scheduler.permissionDenied=s.permission_denied();
        d.scheduler.lostEvents=s.lost_events();
        d.scheduler.parseErrors=s.parse_errors();
        d.scheduler.eventsSeen=s.events_seen();
        d.scheduler.events.reserve(s.events_size());
        for (const auto &e:s.events()) {
            d.scheduler.events.append({e.start_ns(),e.end_ns(),int(e.pid()),int(e.tid()),
                                       e.has_cpu()?int(e.cpu()):-1,displayText(e.comm()),
                                       displayText(e.state()),displayText(e.source()),true});
        }
    }
    updateProcessHealth(d, f);
    d.uptime = "—";
    if (f.has_uptime_sec()) {
        const qint64 t = qint64(f.uptime_sec());
        d.uptime = (t >= 86400 ? QString("%1d ").arg(t / 86400) : QString())
                 + QTime(0, 0).addSecs(int(t % 86400)).toString("HH:mm:ss");
    }
    d.cpu = gap;
    d.cpuPct.clear();
    d.coreNames.clear();
    d.coreCurrent.clear();
    d.corePeaks.clear();
    QHash<QString, QVector<double>> nextCores;
    for (const auto &cpu : f.cpus()) {
        const auto value = cpu.has_busy_pct() ? cpu.busy_pct() : gap;
        if (cpu.name() == "cpu") {
            d.cpu = value;
            d.cpuPct = QVector<double>(cpu.pct().begin(), cpu.pct().end());
            continue;
        }
        auto name = QString::fromStdString(cpu.name());
        d.coreNames.append(name);
        d.coreCurrent.append(value);
        auto &history = nextCores[name] = d.coreHistories.take(name);
        window.push(history, value);
        d.corePeaks.append(corePeak(history));
    }
    d.coreHistories = std::move(nextCores);
    const auto &m = f.memory();
    d.totalGB = m.has_total_bytes() ? m.total_bytes() / 1e9 : gap;
    d.memoryGB = m.has_used_bytes() ? m.used_bytes() / 1e9 : gap;
    d.availableGB = m.has_available_bytes() ? m.available_bytes() / 1e9 : gap;
    d.cachedGB = m.has_cached_bytes() ? m.cached_bytes() / 1e9 : gap;
    d.swapTotalGB = m.has_swap_total_bytes() ? m.swap_total_bytes() / 1e9 : gap;
    d.swapUsedGB = m.has_swap_used_bytes() ? m.swap_used_bytes() / 1e9 : gap;
    d.swapFreeGB = m.has_swap_free_bytes() ? m.swap_free_bytes() / 1e9 : gap;
    window.push(d.cpuHistory, d.cpu);
    window.push(d.memoryHistory, d.memoryGB);
    updateNetwork(d, f, preferredInterface, window);
    d.volumes.clear();
    for (const auto &fs : f.filesystems()) {
        const bool valid = fs.error().empty();
        d.volumes.append(Volume{displayText(fs.mountpoint()),
                                valid ? fs.used_bytes() / 1e9 : gap,
                                valid ? fs.total_bytes() / 1e9 : gap,
                                valid && fs.has_available_bytes() ? fs.available_bytes() / 1e9 : gap,
                                valid && fs.has_used_pct() ? fs.used_pct() : gap,
                                displayText(fs.type()), displayText(fs.error())});
    }
    updateProcesses(f, window.steps);
    return true;
}

void LiveModel::updateProcesses(const wire::Snapshot &f, int steps) {
    auto &d = device_;
    d.processesComplete = f.processes_complete();
    const auto &boot = d.bootId.isEmpty() ? d.sessionId : d.bootId;
    QList<Process> previous;
    previous.swap(d.processes);
    QHash<ProcessKey, int> old;
    old.reserve(previous.size());
    // The GUI may still hold this entire QList. Do not detach and copy it
    // just to move individual rows out of the detached copy.
    for (int i = 0; i < previous.size(); ++i)
        old.insert(previous.at(i).key(), i);
    d.processes.reserve(std::max(qsizetype(f.processes_size()), previous.size()));
    for (const auto &row : f.processes()) {
        const ProcessKey id{boot, int(row.pid()), qint64(row.start_ticks())};
        Process p;
        const auto found = old.constFind(id);
        const bool seen = found != old.cend() && !previous.at(found.value()).exited;
        if (seen) {
            p = previous.at(found.value());
            if (f.seq() == 1) p.path.clear();
        } else {
            p.bootId = boot;
            p.pid = id.pid;
            p.started = id.started;
            p.firstSampleNs = sampleNs_;
            p.firstSeen = d.lastSample;
        }
        old.remove(id);
        absentSince_.remove(id);
        p.lastSeen = d.lastSample;
        p.runtimeSeconds = f.has_uptime_sec()
            ? qint64(std::max(0., f.uptime_sec() - double(p.started) / clockTicks_)) : -1;
        const auto name = displayText(row.name());
        // Unsubscribed instances omit the field. A requested but unreadable
        // path explicitly clears the cache, as does a rename.
        if (p.name != name) p.path.clear();
        if (row.has_exe_path()) p.path = displayText(row.exe_path());
        p.name = name;
        p.user = !row.has_uid() ? QString("—") : row.uid() == 0 ? QString("root") : QString::number(row.uid());
        p.parentPid = int(row.ppid());
        p.threads = int(row.threads());
        p.state = stateName(row.state().front());
        p.uncertain = false;
        p.cpu = row.has_cpu_pct() ? row.cpu_pct() : gap;
        p.rssMiB = row.rss_bytes() / 1048576.;
        p.sample(d.intervalMs, steps, true, tracked_.contains(id));
        if (!seen && haveProcessBaseline_) d.recordProcessEvent(p, d.lastSample, "新发现");
        p.fresh = seen ? p.fresh && sampleNs_ - p.firstSampleNs < 10 * second
                       : haveProcessBaseline_;
        d.processes.append(std::move(p));
    }
    // Missing rows on a partial scan are unknown. A new session can resume
    // matching instances, but cannot timestamp exits that happened offline.
    // Bound both row count and retained series storage during heavy churn.
    // Reserve room for selected instances even when most rows disappear.
    int reserved = std::min(int(tracked_.size()), 32);
    int remainingRows = 4096 - reserved;
    qsizetype remainingPoints = 2'000'000 - reserved * 1201; // about 46 MiB for three series
    for (const auto &prior : std::as_const(previous)) {
        if (old.isEmpty()) break;
        const auto id = prior.key();
        if (!old.contains(id)) continue;
        auto p = prior;
        // The first scan after reconnect may be incomplete.
        if (f.seq() == 1 && !p.exited) p.path.clear();
        if (!p.exited && d.processesComplete) {
            if (!haveProcessBaseline_) {
                absentSince_.remove(id);
                continue;
            }
            p.finish(d.lastSample, "已退出");
            absentSince_.insert(id, retentionNs_);
            d.recordProcessEvent(p, d.lastSample, p.exitReason);
        } else if (!p.exited) {
            if (!absentSince_.contains(id)) absentSince_.insert(id, retentionNs_);
            p.uncertain = true;
            p.fresh = false;
            p.state = "未知";
            p.cpu = p.rssMiB = gap;
            p.sample(d.intervalMs, steps, false, tracked_.contains(id));
        }
        const bool priority = reserved > 0 && tracked_.contains(id);
        if (retentionNs_ - absentSince_.value(id) >= 60 * second ||
            (!priority && (!remainingRows || p.cpuHistory.size() > remainingPoints))) {
            absentSince_.remove(id);
            continue;
        }
        if (priority) --reserved;
        else {
            --remainingRows;
            remainingPoints -= p.cpuHistory.size();
        }
        d.processes.append(std::move(p));
    }
    if (d.processesComplete) haveProcessBaseline_ = true;
}

} // namespace monitor
