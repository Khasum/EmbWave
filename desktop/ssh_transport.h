#pragma once

#include "sample_period.h"
#include <QByteArray>
#include <QString>
#include <functional>

namespace monitor {

struct SshConfig {
    QString host, user, privateKey, fingerprint, binaryRoot, remoteDir;
    quint16 port = 22;
    QByteArray password;
    int intervalMs = 1000;
};

struct SshCallbacks {
    std::function<bool()> cancelled;
    std::function<void(QString)> stage;
    std::function<void()> launching;
    // A complete, unprefixed protobuf message and canonical Linux architecture.
    std::function<bool(QByteArray, QString)> frame;
    // Optional, capability-gated subscription update. Empty means no change.
    std::function<QByteArray()> pathUpdate;
};

struct SshResult {
    enum Code { Stopped, Retry, Fatal, UnknownHost, KeyChanged };
    Code code;
    QString message, fingerprint;
};

// One attempt on a worker thread. All callbacks execute on that thread.
// An unknown host must be verified before a new attempt with its fingerprint.
SshResult runSsh(const SshConfig& config, const SshCallbacks& callbacks);

} // namespace monitor
