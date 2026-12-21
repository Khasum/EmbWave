#pragma once

#include <QDateTime>
#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>
#include <QVector>
#include <cmath>
#include <limits>

namespace monitor {

inline constexpr double missingReading = std::numeric_limits<double>::quiet_NaN();

inline double corePeak(const QVector<double> &history) {
    double peak = missingReading;
    for (double value : history)
        if (std::isfinite(value) && (!std::isfinite(peak) || value > peak)) peak = value;
    return peak;
}

struct Process {
    QString name;
    int pid = 0;
    qint64 started = 0; // live: start_ticks, demo: seconds on the demo timeline
    qint64 runtimeSeconds = -1;
    bool uncertain = false;
    QString user;
    double cpu = 0;
    double rssMiB = 0;
    int threads = 0;
    QString state;
    QString path;
    int parentPid = 0;
    bool exited = false;
    bool fresh = false;
    QVector<double> cpuHistory, rssHistory;
};

struct Volume {
    QString mountpoint;
    double usedGB = 0, totalGB = 0;
    double availableGB = missingReading, usedPct = missingReading;
    QString type, error;
};

struct NetworkCounters {
    quint64 bytes = 0, packets = 0, errors = 0, dropped = 0;
    double rate = missingReading; // decimal MB/s
    QVector<double> history;
};

struct NetworkInterface {
    QString state;
    QStringList addresses;
    quint32 ifindex = 0;
    NetworkCounters rx, tx;
};

struct Device {
    QString name, ip, arch, os;
    bool live = false, processesComplete = true;
    QString bootId, sessionId, interfaceName, hostname;
    QString kernel, cpuModel, board;
    QDateTime lastSample; // PC receipt time of the last accepted frame
    double displayAge = 0; // Seconds since latest sample on the shared dashboard timeline.
    int onlineCpus = 0;
    quint64 processCount = 0, threadCount = 0;
    bool cpuComplete = true, networkComplete = true, filesystemsComplete = true;
    QVector<double> load, cpuPct; // user, nice, system, idle, iowait, irq, softirq, steal
    QStringList coreNames;
    QVector<double> coreCurrent;
    QHash<QString, QVector<double>> coreHistories;
    int collectorPid = 0, intervalMs = 1000;
    quint64 sequence = 0;
    double sampleMs = 0;
    QList<Volume> volumes;
    QStringList interfaces; // current names only; networks may retain a missing interface's history
    QHash<QString, NetworkInterface> networks;
    QString preferredInterface, autoInterface;
    bool online = true;
    double cpu = 0, memoryGB = 0, totalGB = 0, rx = 0, tx = 0;
    double availableGB = missingReading, cachedGB = missingReading;
    double swapTotalGB = missingReading, swapUsedGB = missingReading, swapFreeGB = missingReading;
    QString uptime;
    QVector<double> cpuHistory, memoryHistory, rxHistory, txHistory, corePeaks;
    QList<Process> processes;
    QStringList events;
};

// Project one source onto a display snapshot without touching the worker or re-sampling.
inline void selectInterface(Device &d, const QString &preferred) {
    d.preferredInterface = preferred;
    d.interfaceName = preferred.isEmpty() ? d.autoInterface : preferred;
    const auto it = d.networks.constFind(d.interfaceName);
    d.ip.clear();
    d.rx = d.tx = missingReading;
    if (it == d.networks.cend()) {
        d.rxHistory.fill(missingReading, d.cpuHistory.size());
        d.txHistory = d.rxHistory;
        return;
    }
    d.rxHistory = it->rx.history;
    d.txHistory = it->tx.history;
    if (!d.interfaces.contains(d.interfaceName)) return;
    d.rx = it->rx.rate;
    d.tx = it->tx.rate;
    for (const auto &address : it->addresses) {
        d.ip = address;
        if (!address.contains(':')) break;
    }
}

// Each device has 60 seconds of samples inclusive of both ends, oldest first.
// Non-finite values are missing samples, never substitute zero.
struct Snapshot {
    qint64 seconds = 0;
    QList<Device> devices;
};

class DemoSource {
public:
    DemoSource();
    void advance();
    void setOnline(int index, bool online);
    const Snapshot &snapshot() const { return data_; }
private:
    Snapshot data_;
    int taskCountdown_ = 5;
    QHash<qint64, qint64> taskExits_;
};

} // namespace monitor
