#pragma once

#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>
#include <QVector>

namespace monitor {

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
};

struct Device {
    QString name, ip, arch, os;
    bool live = false, processesComplete = true;
    QString bootId, sessionId, interfaceName, hostname;
    int collectorPid = 0;
    quint64 sequence = 0;
    double sampleMs = 0;
    QList<Volume> volumes;
    QStringList interfaces;
    bool online = true;
    double cpu = 0, memoryGB = 0, totalGB = 0, rx = 0, tx = 0;
    QString uptime;
    QVector<double> cpuHistory, memoryHistory, rxHistory, txHistory, corePeaks;
    QList<Process> processes;
    QStringList events;
};

// One sample per second. Histories contain the last 61 samples, oldest first.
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
