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
    qint64 started = 0; // seconds on the demo timeline; never use PID alone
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

struct Device {
    QString name, ip, arch, os;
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
