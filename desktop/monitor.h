#pragma once

#include "timing.h"

#include <QDateTime>
#include <QHash>
#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>
#include <algorithm>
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

// Device-scoped. If Linux does not expose a boot ID, the session ID keeps
// an instance from another connection out of the same time series.
struct ProcessKey {
    QString bootId;
    int pid = 0;
    qint64 started = 0;
    bool operator==(const ProcessKey &) const = default;
    friend size_t qHash(const ProcessKey &key, size_t seed = 0) noexcept {
        return qHashMulti(seed, key.bootId, key.pid, key.started);
    }
};

struct ProcessEvent {
    ProcessKey key;
    QDateTime time;
    QString name, action;
    bool exited = false;
};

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
    QString bootId, exitReason;
    QDateTime firstSeen, lastSeen, exitedAt; // PC observation times
    quint64 firstSampleNs = 0; // device monotonic time, for the "new" indicator
    QVector<double> cpuHistory, rssHistory, threadHistory;
    int historySeconds = 60;
    ProcessKey key() const { return {bootId, pid, started}; }

    // Switch retention without changing the sample period. Right-align the
    // earlier, shorter history, leaving unknown time and lost samples blank.
    void sample(int intervalMs, int steps, bool valid, bool tracked) {
        if (exited) return;
        historySeconds = tracked ? 600 : 60;
        const int points = historySeconds * 1000 / intervalMs + 1;
        const auto push = [&](QVector<double> &history, double value) {
            const int keep = std::min(int(history.size()), points - steps);
            if (keep <= 0) {
                history.fill(missingReading, points);
            } else if (history.size() == points && history.isDetached()) {
                std::move(history.begin() + steps, history.end(), history.begin());
                std::fill(history.end() - steps, history.end(), missingReading);
            } else {
                // Published snapshots still own the original buffer. Copy
                // only the surviving range instead of detaching then shifting.
                QVector<double> resized;
                resized.reserve(points);
                resized.resize(points - keep - steps, missingReading);
                resized.append(history.cend() - keep, history.cend());
                resized.resize(points, missingReading);
                history.swap(resized);
            }
            if (valid) history.last() = value;
        };
        push(cpuHistory, cpu);
        push(rssHistory, rssMiB);
        push(threadHistory, threads);
    }

    void finish(const QDateTime &observed, const QString &reason) {
        // Incomplete scans and disconnects may have added empty slots since
        // lastSeen. Anchor the immutable exit view at the last observed sample.
        int trailing = 0;
        for (auto it = threadHistory.crbegin(); it != threadHistory.crend() && !std::isfinite(*it); ++it)
            ++trailing;
        if (trailing && trailing < threadHistory.size()) {
            for (auto *v : {&cpuHistory, &rssHistory, &threadHistory}) {
                std::move_backward(v->begin(), v->end() - trailing, v->end());
                std::fill_n(v->begin(), trailing, missingReading);
            }
            cpu = cpuHistory.last();
            rssMiB = rssHistory.last();
        }
        exited = true;
        uncertain = fresh = false;
        state = "已退出";
        exitedAt = observed;
        exitReason = reason;
    }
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

// Per-scan counts and session totals. A missing UID or path does not
// invalidate the process identity. The six skip reasons are disjoint.
struct ScanCounts {
    quint64 vanished = 0, denied = 0, readError = 0, malformed = 0, capped = 0, duplicate = 0;
    quint64 uidMissing = 0, pathMissing = 0, scanFailed = 0, selfMissing = 0;
    void add(const ScanCounts &c) {
        vanished += c.vanished;
        denied += c.denied;
        readError += c.readError;
        malformed += c.malformed;
        capped += c.capped;
        duplicate += c.duplicate;
        uidMissing += c.uidMissing;
        pathMissing += c.pathMissing;
        scanFailed += c.scanFailed;
        selfMissing += c.selfMissing;
    }
};

struct ProcessHealth {
    bool available = false, disabled = false;
    ScanCounts current, total;
    quint64 incomplete = 0, skipped = 0, unknown = 0;
    QDateTime lastIncomplete;
};

// Optional kernel scheduler evidence received from a collector. An empty
// event list is meaningful only together with capability flags and counters.
// Timestamps remain in the device CLOCK_MONOTONIC domain.
struct SchedulerEvent {
    quint64 startNs=0, endNs=0;
    int pid=0, tid=0, cpu=-1;
    QString comm, state, source;
    bool precise=true;
};

struct SchedulerInfo {
    QString backend, status;
    bool supported=false, permissionDenied=false;
    quint64 lostEvents=0, parseErrors=0, eventsSeen=0;
    QList<SchedulerEvent> events;
};

struct Device {
    QString name, ip, arch, os;
    QString dashboardId; // stable profile ID, independent of alias and sidebar order
    bool live = false, processesComplete = true, supportsPaths = false;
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
    QString collectorVersion;
    int collectorPid = 0, intervalMs = 1000;
    quint64 sequence = 0;
    double sampleMs = 0;
    double collectorCpu = missingReading, collectorMiB = missingReading;
    quint64 skippedIntervals = 0, droppedSnapshots = 0, skippedProcesses = 0;
    quint64 coalesced = 0; // GUI notifications superseded in this session
    qsizetype payloadBytes = 0;
    TimingStats timing;
    quint64 deviceNs = 0, receivedNs = 0, rawNs = 0; // independent monotonic clock domains
    SchedulerInfo scheduler;
    ProcessHealth processHealth;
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
    QList<ProcessEvent> processEvents; // newest first
    QStringList events;

    void recordProcessEvent(const Process &p, const QDateTime &time, const QString &action) {
        processEvents.prepend({p.key(), time, p.name, action, p.exited});
        if (processEvents.size() > 128) processEvents.removeLast();
        events.prepend(QString("%1   %2 %3    PID %4")
                       .arg(time.toString("HH:mm:ss"), p.name, action, QString::number(p.pid)));
        if (events.size() > 32) events.removeLast();
    }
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

// Each history is inclusive of both ends, oldest first. Device-wide series
// cover 60 seconds, process series use Process::historySeconds.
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
    void setTracked(int index, const QSet<ProcessKey> &keys);
    const Snapshot &snapshot() const { return data_; }
private:
    Snapshot data_;
    int taskCountdown_ = 5;
    QHash<qint64, qint64> taskExits_;
    QHash<int, QSet<ProcessKey>> tracked_;
};

} // namespace monitor
