#pragma once

#include "sample_period.h"
#include <QByteArray>
#include <QByteArrayView>
#include <QString>
#include <functional>

namespace monitor {

struct SshConfig {
    QString host, user, privateKey, fingerprint, binaryRoot, remoteDir;
    quint16 port = 22;
    QByteArray password;
    int intervalMs = 1000;
    bool systemOnly = false; // Resource baseline without process enumeration.
    // Nonzero only on a dedicated, user-initiated Watch session.
    int watchPid = 0;
    qint64 watchStart = 0;
    QString watchBoot;
    bool watchInfo = false; // Read-only identity and capability preflight.
    bool point = false; // Independent, explicitly armed Perf session.
};

struct SshCallbacks {
    std::function<bool()> cancelled;
    std::function<void(QString)> stage;
    std::function<void()> launching;
    // A complete, unprefixed Snapshot (Watch uses JSON) and Linux architecture.
    std::function<bool(QByteArray, QString)> frame;
    // Optional subscription update (PATHS or Watch SET). Empty means no change.
    std::function<QByteArray()> pathUpdate;
    // A live stream has failed. Cleanup can still take up to 1.5 seconds.
    std::function<void(const QString&)> streamLost;
};

struct SshResult {
    enum Code { Stopped, Retry, Fatal, UnknownHost, KeyChanged };
    Code code;
    QString message, fingerprint;
};

// One attempt on a worker thread. All callbacks execute on that thread.
// An unknown host must be verified before a new attempt with its fingerprint.
SshResult runSsh(const SshConfig& config, const SshCallbacks& callbacks);

// Transport internals shared with the offline fault tests. A bad configuration
// or frame throws SshResult, just like an error in the nonblocking I/O loop.
namespace ssh_detail {
struct Deployment {
    QByteArray directory, command;
};
Deployment deployment(const SshConfig& config);
SshResult remoteFailure(int status, QByteArrayView diagnostics, bool partialFrame);
SshResult sftpFailure(unsigned long status, const QString& fallback);
QByteArray takeFrame(QByteArray& input);
} // namespace ssh_detail

} // namespace monitor
