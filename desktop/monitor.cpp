#include "monitor.h"

#include <QTime>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <utility>

namespace monitor {
namespace {
constexpr qint64 start = 200000;
constexpr int samples = 61;
constexpr double gap = std::numeric_limits<double>::quiet_NaN();

struct Board {
    const char *name;
    int cores, uptime;
    double cpu, ram, capacity, rx, tx;
    const char *worker, *transport;
};

constexpr std::array boards{
    Board{"Orin-01", 12, 45378, 38.2, 8.2, 32, 2.1, 374.8, "adc_forwarder", "tcp_sender"},
    Board{"Orin-02", 8, 31522, 57.6, 6.4, 16, 198.5, 0.8, "radar_proc", "tcp_receiver"},
    Board{"Linux-PC", 16, 195120, 24.1, 18.2, 64, 374.6, 1.6, "adc_receiver", "data_writer"}
};

struct Task {
    const char *name;
    int pid, age, threads;
    double cpu, rss;
};

constexpr Task tasks[] = {
    {"adc_forwarder", 2831, 756, 8, 82.6, 128},
    {"tcp_sender", 2833, 755, 4, 34.2, 64},
    {"data_parser", 2840, 754, 6, 23.1, 96},
    {"recorder", 3125, 8, 3, 12.5, 52},
    {"Xorg", 1082, 27000, 6, 3.4, 88},
    {"embwave-collector", 2601, 908, 5, 1.2, 16},
    {"gnome-shell", 1584, 26800, 16, 0.8, 264},
    {"sshd", 1024, 28000, 1, 0.5, 8},
    {"irqbalance", 856, 28100, 2, 0.4, 4},
    {"journald", 385, 28400, 1, 0.3, 27},
    {"systemd", 1, 0, 1, 0.2, 12},
    {"dbus-daemon", 722, 28200, 1, 0.1, 4},
    {"cron", 894, 28300, 1, 0.1, 3},
    {"bash", 2301, 1135, 1, 0.0, 6},
    {"rsyslogd", 854, 28160, 4, 0.0, 7}
};
constexpr Task transient{"adc_test", 2750, 0, 2, 16.8, 44};

QDateTime observedTime(qint64 now) {
    return QDateTime(QDate::currentDate(), QTime(14, 32, 20)).addSecs(now - start);
}

void push(QVector<double> &v, double point) {
    if (v.size() >= samples)
        v.removeFirst();
    v.append(point);
}

// Deterministic samples shared by both ends of the transfer and the CPU curves.
// The first dip is visible 20 seconds before the initial viewport's right edge.
double pulse(qint64 now) {
    const double dt = std::remainder(double(now - start + 20), 60.0);
    return std::exp(-0.46 * dt * dt);
}

double variation(qint64 now, int channel) {
    const auto t = now - start;
    return 0.6 * std::sin(t * (2.73 + channel * 0.17)) +
           0.4 * std::sin(t * (0.93 + channel * 0.09));
}

void sampleTraffic(NetworkCounters &io, double rate, bool online) {
    if (online) {
        io.rate = rate;
        const auto bytes = quint64(std::round(rate * 1e6));
        io.bytes += bytes;
        io.packets += (bytes + 1459) / 1460;
    }
    push(io.history, online ? rate : gap);
}

void countProcesses(Device &d) {
    d.processCount = d.threadCount = 0;
    for (const auto &p : std::as_const(d.processes)) {
        if (p.exited) continue;
        ++d.processCount;
        d.threadCount += p.threads;
    }
}

void sampleDevice(Device &d, int index, qint64 now) {
    const auto &b = boards[index];
    const double noise = variation(now, index);
    if (d.online) {
        const qint64 uptime = b.uptime + now - start;
        d.lastSample = observedTime(now);
        d.uptime = (uptime >= 86400 ? QStringLiteral("%1d ").arg(uptime / 86400) : QString())
                 + QTime(0, 0).addSecs(int(uptime % 86400)).toString("HH:mm:ss");
        const double event = pulse(now);
        d.cpu = b.cpu + 4 * noise;
        d.memoryGB = b.ram + 0.18 * std::sin((now - start) / 30.0);
        d.availableGB = d.totalGB - d.memoryGB;
        d.cachedGB = b.capacity * 0.12 + 0.05 * noise;
        d.rx = b.rx + noise * 0.3;
        d.tx = b.tx + noise * 0.3;
        if (index == 0) {
            d.cpu += (83 - d.cpu) * event;
            d.tx += (284.6 - d.tx) * event;
        } else if (index == 2) {
            d.rx += (284.3 - d.rx) * event;
        }
        d.cpuPct = {d.cpu * .72, 0, d.cpu * .22, 99.5 - d.cpu, .5, d.cpu * .01, d.cpu * .05, 0};
        d.load = {d.cpu * b.cores / 100., b.cpu * b.cores / 100., b.cpu * b.cores / 105.};
    }
    push(d.cpuHistory, d.online ? d.cpu : gap);
    push(d.memoryHistory, d.online ? d.memoryGB : gap);
    auto &nic = d.networks[d.autoInterface];
    auto &loopback = d.networks["lo"];
    sampleTraffic(nic.rx, d.rx, d.online);
    sampleTraffic(nic.tx, d.tx, d.online);
    sampleTraffic(loopback.rx, 0.2 + noise * 0.1, d.online);
    sampleTraffic(loopback.tx, 0.2 + noise * 0.1, d.online);
    selectInterface(d, {});

    // Generate each point once. The history and bars share the same samples.
    for (int core = 0; core < b.cores; ++core) {
        auto &history = d.coreHistories[d.coreNames.at(core)];
        if (d.online) {
            const double phase = (core - 3) * 6.28318530718 / b.cores + 0.04 * (now - start + 20);
            d.coreCurrent[core] = d.cpu + 15.6 * std::cos(phase);
        }
        push(history, d.online ? d.coreCurrent.at(core) : gap);
        d.corePeaks[core] = corePeak(history);
    }
}

void sampleProcess(Process &p, const Task &task, int index, qint64 now, bool online, bool tracked = false) {
    if (p.exited)
        return;
    const bool available = online && now >= p.started;
    if (available) {
        p.lastSeen = observedTime(now);
        if (!p.firstSeen.isValid()) p.firstSeen = p.lastSeen;
        p.runtimeSeconds = now - p.started;
        const double v = variation(now, task.pid % 17 + index);
        p.cpu = task.cpu * (1 + v * 0.07);
        p.rssMiB = task.rss + std::round(2 * std::sin((now - start) / 25.0));
        if (index == 0 && task.pid == 2831)
            p.cpu += (100 - p.cpu) * pulse(now);
        if (index == 0 && task.pid == 2833)
            p.cpu += (27 - p.cpu) * pulse(now);
        p.fresh = now - p.started < 10;
    }
    p.sample(1000, 1, available, tracked);
}

Process createProcess(const Task &task, int index, qint64 now) {
    Process p;
    const auto &b = boards[index];
    p.name = QString::fromLatin1(task.pid == 2831 ? b.worker :
                                 task.pid == 2833 ? b.transport : task.name);
    p.pid = task.pid;
    p.bootId = QString("demo-%1").arg(index);
    p.started = now - (task.pid == 1 ? b.uptime : task.age);
    p.user = task.pid <= 1082 ? "root" : (index == 2 ? "dev" : "nvidia");
    p.threads = task.threads;
    p.state = task.pid >= 2601 ? QStringLiteral("运行") : QStringLiteral("休眠");
    p.parentPid = task.pid == 1 ? 0 : task.pid >= 2601 ? 2301 : 1;
    p.path = (task.pid >= 2750 ? QStringLiteral("/opt/%1/").arg(index == 1 ? "radar" : "adc")
                               : QStringLiteral("/usr/bin/")) + p.name;
    for (int ago = samples - 1; ago >= 0; --ago)
        sampleProcess(p, task, index, now - ago, true);
    return p;
}

} // namespace

DemoSource::DemoSource() {
    data_.seconds = start;
    for (int i = 0; i < int(boards.size()); ++i) {
        Device d;
        d.name = QString::fromLatin1(boards[i].name);
        d.ip = QStringLiteral("192.168.1.%1").arg(101 + i);
        d.arch = i == 2 ? "x86_64" : "ARM64";
        d.os = i == 2 ? "Ubuntu 24.04" : "Ubuntu 22.04";
        d.hostname = d.name.toLower();
        d.bootId = QString("demo-%1").arg(i);
        d.dashboardId = d.bootId;
        d.supportsPaths = true;
        d.cpuModel = i == 2 ? "AMD Ryzen 7 7700" : "ARM Cortex-A78AE";
        d.board = i == 2 ? "Linux PC" : i == 0 ? "Jetson AGX Orin" : "Jetson Orin NX";
        d.kernel = i == 2 ? "6.8.0-generic" : "5.15.148-tegra";
        d.onlineCpus = boards[i].cores;
        d.coreCurrent.resize(d.onlineCpus);
        d.corePeaks.resize(d.onlineCpus);
        for (int n = 0; n < d.onlineCpus; ++n) d.coreNames.append(QString("cpu%1").arg(n));
        d.totalGB = boards[i].capacity;
        d.swapTotalGB = i == 0 ? 0 : 4;
        d.swapUsedGB = i == 2 ? 0.1 : 0;
        d.swapFreeGB = d.swapTotalGB - d.swapUsedGB;
        d.autoInterface = "eth0";
        d.interfaces = {d.autoInterface, "lo"};
        d.networks.insert(d.autoInterface, NetworkInterface{"up", {d.ip}, 2, {}, {}});
        d.networks.insert("lo", NetworkInterface{"unknown", {"127.0.0.1", "::1"}, 1, {}, {}});
        const double root = 42.8 + i * 12.5, data = 186.4 + i * 12.5;
        d.volumes = {{"/", root, 128, 126 - root, root * 100 / 128, "ext4", {}},
                     {"/data", data, 512, 510 - data, data * 100 / 512, "ext4", {}}};
        for (int ago = samples - 1; ago >= 0; --ago)
            sampleDevice(d, i, start - ago);
        for (const auto &task : tasks)
            d.processes.append(createProcess(task, i, start));
        if (i == 0) {
            Task previous = transient;
            previous.age = 113;
            auto p = createProcess(previous, i, start - 15);
            p.finish(observedTime(start - 15), "已退出");
            taskExits_.insert(p.started, start - 15);
            d.recordProcessEvent(p, p.exitedAt, p.exitReason);
            d.processes.append(p);
        }
        d.recordProcessEvent(d.processes[3], d.processes[3].firstSeen, "已启动");
        countProcesses(d);
        data_.devices.append(std::move(d));
    }
}

void DemoSource::advance() {
    const auto now = ++data_.seconds;
    for (int i = 0; i < data_.devices.size(); ++i) {
        auto &d = data_.devices[i];
        sampleDevice(d, i, now);
        const auto tracked = tracked_.value(i);
        for (qsizetype n = 0; n < d.processes.size(); ++n) {
            const Task &spec = n < qsizetype(std::size(tasks)) ? tasks[n] : transient;
            auto &p = d.processes[n];
            sampleProcess(p, spec, i, now, d.online, tracked.contains(p.key()));
        }
    }

    auto &d = data_.devices[0];
    d.processes.removeIf([this, now](const Process &p) {
        if (!p.exited || now - taskExits_.value(p.started) < 60)
            return false;
        taskExits_.remove(p.started);
        return true;
    });
    // Never infer a task exit from a lost connection. Only the demo timer
    // creates process events, and pauses whenever its device is offline.
    if (!d.online || --taskCountdown_ > 0)
        return;
    if (d.processes.last().pid == transient.pid && !d.processes.last().exited) {
        auto &p = d.processes.last();
        p.finish(d.lastSample, "已退出");
        taskExits_.insert(p.started, now);
        taskCountdown_ = 55;
    } else {
        d.processes.append(createProcess(transient, 0, now));
        taskCountdown_ = 12;
    }
    d.recordProcessEvent(d.processes.last(), d.lastSample,
                         d.processes.last().exited ? "已退出" : "已启动");
    countProcesses(d);
}

void DemoSource::setTracked(int index, const QSet<ProcessKey> &keys) {
    if (index >= 0 && index < data_.devices.size()) tracked_.insert(index, keys);
}

void DemoSource::setOnline(int index, bool online) {
    if (index >= 0 && index < data_.devices.size())
        data_.devices[index].online = online;
}

} // namespace monitor
