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
               const QString &preferredInterface, QString &error);
    const Device &device() const { return device_; }
    void disconnected();

private:
    void updateProcesses(const embwave::v1::Snapshot &frame, int steps);
    Device device_;
    quint64 sampleNs_ = 0, clockTicks_ = 0, pageSize_ = 0;
    bool haveProcessBaseline_ = false;
    QHash<QString, QVector<double>> coreHistories_;
    QHash<QPair<int, qint64>, quint64> absentSince_;
};

} // namespace monitor
