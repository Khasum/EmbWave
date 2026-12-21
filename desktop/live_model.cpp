#include "snapshot.pb.h"
#include "live_model.h"

#include <QSet>
#include <QTime>
#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace monitor {
namespace {
namespace wire = embwave::v1;
using Key = QPair<int, qint64>;
constexpr double gap = std::numeric_limits<double>::quiet_NaN();
constexpr quint64 second = 1'000'000'000;
constexpr int points = 61;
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
    quint64 threads = 0;
    QSet<quint32> seen;
    const auto &self = f.collector();
    for (const auto &p : f.processes()) {
        if (!p.pid() || p.pid() > INT_MAX || seen.contains(p.pid()) ||
            !p.has_ppid() || p.ppid() > INT_MAX || !p.has_name() || p.name().size() > 256 ||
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
    }
    return threads == f.thread_count() &&
           (!f.processes_complete() || (!f.skipped_processes() && seen.contains(self.pid())));
}

bool validSystem(const wire::Snapshot &f) {
    const auto &m = f.memory();
    if (!f.has_cpu_complete() || !f.has_network_complete() || !f.has_filesystems_complete() ||
        !f.has_memory() || f.cpus_size() > 4097 || f.interfaces_size() > 4096 ||
        f.filesystems_size() > 4096 || f.filesystems_sample_ns() > f.monotonic_ns() ||
        (f.has_uptime_sec() && (!validRate(f.uptime_sec()) || f.uptime_sec() > 1e12)) ||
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
        if (name.isEmpty() || name.size() > 64 || names.contains(name)) return false;
        names.insert(name);
        for (const auto *io : {&nic.rx(), &nic.tx()}) {
            if (!io->has_bytes() || !io->has_packets() || !io->has_errors() || !io->has_dropped() ||
                (io->has_bytes_per_sec() && (!validRate(io->bytes_per_sec()) || f.seq() == 1)))
                return false;
        }
    }
    for (const auto &fs : f.filesystems()) {
        if (fs.mountpoint().empty() || fs.mountpoint().size() > 16384 ||
            (fs.error().empty() && (!fs.has_used_bytes() || !fs.has_total_bytes() ||
                                   fs.used_bytes() > fs.total_bytes())))
            return false;
    }
    return true;
}

// Histories are indexed by seconds, not by the number of frames received.
void push(QVector<double> &history, double value, int steps = 1) {
    if (history.isEmpty() || steps >= points) {
        history.fill(gap, points);
    } else {
        std::move(history.begin() + steps, history.end(), history.begin());
        std::fill(history.end() - steps, history.end(), gap);
    }
    history.last() = value;
}

void updateNetwork(Device &d, const wire::Snapshot &f, const QString &preferred, int steps) {
    d.interfaces.clear();
    const wire::Interface *chosen = nullptr;
    int best = -1;
    for (const auto &nic : f.interfaces()) {
        const auto name = displayText(nic.name());
        d.interfaces.append(name);
        if (!preferred.isEmpty() && preferred != name) continue;
        const int priority = (name != "lo" ? 8 : 0) + (nic.operstate() == "up" ? 4 : 0) +
                             (nic.addresses_size() ? 2 : 0) + (name == d.interfaceName ? 1 : 0);
        if (priority > best) {
            chosen = &nic;
            best = priority;
        }
    }
    const auto name = chosen ? displayText(chosen->name()) :
                      !preferred.isEmpty() ? preferred : d.interfaceName;
    if (d.interfaceName != name) {
        d.interfaceName = name;
        d.txHistory.clear();
        d.rxHistory.clear();
    }
    d.ip.clear();
    d.rx = d.tx = gap;
    if (chosen) {
        for (const auto &address : chosen->addresses()) {
            d.ip = displayText(address);
            if (!d.ip.contains(':')) break;
        }
        if (chosen->rx().has_bytes_per_sec()) d.rx = chosen->rx().bytes_per_sec() / 1e6;
        if (chosen->tx().has_bytes_per_sec()) d.tx = chosen->tx().bytes_per_sec() / 1e6;
    }
    push(d.rxHistory, d.rx, steps);
    push(d.txHistory, d.tx, steps);
}

QString stateName(char state) {
    switch (state) {
    case 'R': return "运行";
    case 'S': case 'I': return "休眠";
    case 'D': return "不可中断";
    case 'T': case 't': return "停止";
    case 'Z': return "僵尸";
    case 'X': case 'x': return "终止";
    default: return "未知";
    }
}

void event(Device &d, const Process &p) {
    // Use PC observation time. No claim about the exact kernel event time.
    d.events.prepend(QString("%1   %2 %3    PID %4")
                     .arg(QTime::currentTime().toString("HH:mm:ss"), p.name,
                          p.exited ? "已退出" : "新发现", QString::number(p.pid)));
    if (d.events.size() > 32) d.events.removeLast();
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
    device_.cpu = device_.rx = device_.tx = device_.memoryGB = gap;
    for (auto *series : {&device_.cpuHistory, &device_.memoryHistory,
                         &device_.rxHistory, &device_.txHistory})
        push(*series, gap);
    for (auto &history : coreHistories_) push(history, gap);
    for (auto &p : device_.processes) {
        if (p.exited) continue;
        p.fresh = false;
        p.uncertain = true;
        push(p.cpuHistory, gap);
        push(p.rssHistory, gap);
    }
}

bool LiveModel::apply(const QByteArray &payload, const QString &expectedArch,
                      const QString &preferredInterface, QString &error) {
    error.clear();
    auto fail = [&](const QString &reason) { error = reason; return false; };
    wire::Snapshot f;
    if (payload.isEmpty() || payload.size() > 16 * 1024 * 1024 ||
        !f.ParseFromArray(payload.constData(), int(payload.size())))
        return fail("快照长度或 Protobuf 格式无效");
    const auto &host = f.host();
    const auto &self = f.collector();
    if (f.schema_version() != 1 || self.version() != "0.1.0" || f.interval_ms() != 1000)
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
            expectedArch != d.arch || self.pid() != quint32(d.collectorPid) ||
            clockTicks_ != host.clock_ticks() || pageSize_ != host.page_size())
            return fail("采集会话或主机身份发生变化");
        if (f.seq() != d.sequence + 1 || f.monotonic_ns() <= sampleNs_ ||
            f.elapsed_ns() != f.monotonic_ns() - sampleNs_)
            return fail("快照序号或采样时间不连续");
    }
    if (!validProcesses(f) || !validSystem(f)) return fail("快照指标或计数不一致");

    // Unknown boot identity is meaningful only inside one session.
    if (first && (boot.isEmpty() || boot != d.bootId || f.monotonic_ns() <= sampleNs_ ||
                  host.clock_ticks() != clockTicks_ || host.page_size() != pageSize_))
        *this = LiveModel{};
    int steps = 1;
    if (sampleNs_) {
        const auto delta = quint64(f.monotonic_ns()) - sampleNs_;
        const auto rounded = delta / second + (delta % second >= second / 2);
        // disconnected() already appended one explicit gap.
        steps = std::clamp(int(std::min<quint64>(rounded, points + 1)) - int(first), 1, points);
    }
    sampleNs_ = f.monotonic_ns();
    clockTicks_ = host.clock_ticks();
    pageSize_ = host.page_size();
    d.online = true;
    d.arch = expectedArch;
    d.bootId = boot;
    d.hostname = d.name = hostname;
    d.os = displayText(host.has_os() ? host.os() : host.kernel());
    d.sessionId = session;
    d.collectorPid = int(self.pid());
    d.sequence = f.seq();
    d.sampleMs = self.sample_us() / 1000.;
    d.uptime = "—";
    if (f.has_uptime_sec()) {
        const qint64 t = qint64(f.uptime_sec());
        d.uptime = (t >= 86400 ? QString("%1d ").arg(t / 86400) : QString())
                 + QTime(0, 0).addSecs(int(t % 86400)).toString("HH:mm:ss");
    }
    d.cpu = gap;
    d.corePeaks.clear();
    QHash<QString, QVector<double>> nextCores;
    for (const auto &cpu : f.cpus()) {
        const auto value = cpu.has_busy_pct() ? cpu.busy_pct() : gap;
        if (cpu.name() == "cpu") {
            d.cpu = value;
            continue;
        }
        auto name = QString::fromStdString(cpu.name());
        auto &history = nextCores[name] = coreHistories_.take(name);
        push(history, value, steps);
        double peak = gap;
        for (double v : std::as_const(history))
            if (std::isfinite(v) && (!std::isfinite(peak) || v > peak)) peak = v;
        d.corePeaks.append(peak);
    }
    coreHistories_ = std::move(nextCores);
    const auto &m = f.memory();
    d.totalGB = m.has_total_bytes() ? m.total_bytes() / 1e9 : gap;
    d.memoryGB = m.has_used_bytes() ? m.used_bytes() / 1e9 : gap;
    push(d.cpuHistory, d.cpu, steps);
    push(d.memoryHistory, d.memoryGB, steps);
    updateNetwork(d, f, preferredInterface, steps);
    d.volumes.clear();
    for (const auto &fs : f.filesystems()) {
        const bool valid = fs.error().empty();
        d.volumes.append(Volume{displayText(fs.mountpoint()),
                                valid ? fs.used_bytes() / 1e9 : gap,
                                valid ? fs.total_bytes() / 1e9 : gap});
    }
    updateProcesses(f, steps);
    return true;
}

void LiveModel::updateProcesses(const wire::Snapshot &f, int steps) {
    auto &d = device_;
    d.processesComplete = f.processes_complete();
    QList<Process> previous;
    previous.swap(d.processes);
    QHash<Key, int> old;
    for (int i = 0; i < previous.size(); ++i) {
        const auto &p = previous.at(i);
        old.insert({p.pid, p.started}, i);
    }
    d.processes.reserve(f.processes_size());
    for (const auto &row : f.processes()) {
        const Key id{int(row.pid()), qint64(row.start_ticks())};
        Process p;
        const auto found = old.constFind(id);
        const bool seen = found != old.cend() && !previous.at(found.value()).exited;
        if (seen) p = std::move(previous[found.value()]);
        old.remove(id);
        absentSince_.remove(id);
        p.pid = id.first;
        p.started = id.second;
        p.runtimeSeconds = f.has_uptime_sec()
            ? qint64(std::max(0., f.uptime_sec() - double(p.started) / clockTicks_)) : -1;
        p.name = displayText(row.name());
        p.user = !row.has_uid() ? QString("—") : row.uid() == 0 ? QString("root") : QString::number(row.uid());
        p.parentPid = int(row.ppid());
        p.threads = int(row.threads());
        p.state = stateName(row.state().front());
        p.uncertain = false;
        p.cpu = row.has_cpu_pct() ? row.cpu_pct() : gap;
        p.rssMiB = row.rss_bytes() / 1048576.;
        push(p.cpuHistory, p.cpu, steps);
        push(p.rssHistory, p.rssMiB, steps);
        if (!seen && haveProcessBaseline_) event(d, p);
        p.fresh = seen ? p.fresh && p.runtimeSeconds >= 0 && p.runtimeSeconds < 10
                       : haveProcessBaseline_;
        d.processes.append(std::move(p));
    }
    // Missing rows on a partial scan are unknown. A new session can resume
    // matching instances, but cannot timestamp exits that happened offline.
    int retained = 0;
    for (auto &p : previous) {
        const Key id{p.pid, p.started};
        if (!old.contains(id)) continue;
        if (!p.exited && d.processesComplete) {
            if (!haveProcessBaseline_) {
                absentSince_.remove(id);
                continue;
            }
            p.exited = true;
            p.uncertain = false;
            p.fresh = false;
            p.state = "已退出";
            absentSince_.insert(id, sampleNs_);
            event(d, p);
        } else if (!p.exited) {
            if (!p.uncertain || !absentSince_.contains(id)) absentSince_.insert(id, sampleNs_);
            p.uncertain = true;
            p.fresh = false;
            p.state = "未知";
            p.cpu = p.rssMiB = gap;
            push(p.cpuHistory, gap, steps);
            push(p.rssHistory, gap, steps);
        }
        if (sampleNs_ - absentSince_.value(id) >= 60 * second || retained >= 4096) {
            absentSince_.remove(id);
            continue;
        }
        ++retained;
        d.processes.append(std::move(p));
    }
    if (d.processesComplete) haveProcessBaseline_ = true;
}

} // namespace monitor
