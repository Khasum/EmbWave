#pragma once

#include "monitor.h"
#include <QByteArray>

namespace embwave::v1 { class Snapshot; }

namespace monitor {

// One instance per SSH endpoint. apply() receives an unframed protobuf payload.
// A failed validation leaves the last accepted snapshot untouched.
class LiveModel {
public:
    LiveModel();
    bool apply(const QByteArray &payload, const QString &expectedArch,
               const QString &preferredInterface, QString &error, int expectedIntervalMs = 1000,
               quint64 receivedNs = 0);
    static quint64 receiptTimeNs();
    const Device &device() const { return device_; }
    void setTracked(const QSet<ProcessKey> &keys) { tracked_ = keys; }
    void disconnected();

private:
    void updateProcesses(const embwave::v1::Snapshot &frame, int steps);
    Device device_;
    TimingTracker timing_;
    quint64 sampleNs_ = 0, clockTicks_ = 0, pageSize_ = 0;
    quint64 retentionNs_ = 0; // monotonic elapsed time, independent of a boot's time origin
    bool haveProcessBaseline_ = false;
    QSet<ProcessKey> tracked_;
    QHash<ProcessKey, quint64> absentSince_;
};

} // namespace monitor
