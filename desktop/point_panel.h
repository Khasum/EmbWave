#pragma once
#include "conditional_point.h"
#include "ssh_transport.h"
#include <QByteArray>
#include <QObject>
#include <functional>
#include <memory>

class QTabWidget;
namespace monitor {
class SourceView;
class PointPanel final : public QObject {
public:
    PointPanel(SourceView *source, QTabWidget *right, QTabWidget *bottom);
    ~PointPanel() override;
    std::function<bool(SshConfig&)> configure;
    // Defaults to the real SSH transport. Tests may inject a deterministic
    // point-channel transport without changing the production path.
    std::function<SshResult(const SshConfig&,const SshCallbacks&)> transport=runSsh;
    std::function<void()> stateChanged;
    // Called on the GUI thread after a point-channel JSON frame is decoded.
    // Recording consumers should copy or enqueue immediately.
    std::function<void(const QByteArray&,quint64)> rawEvent;
    std::function<void(const QByteArray&)> rawConfig;
    // Conditional capture is explicit and runs on the already decoded point
    // channel. It never executes in the hardware-breakpoint hit path.
    std::function<bool(const ConditionalPointRule&,QString&)> conditionalStart;
    std::function<bool(const ConditionalPointRule&,QString&)> conditionalDeviceStart;
    std::function<bool(const ConditionalPointRule&,QString&)> conditionalDeviceArmed;
    std::function<bool(const QByteArray&,QString&)> conditionalIngest;
    std::function<bool(const QString&,QString&)> conditionalStop;
    std::function<bool(const QString&,QString&)> conditionalDeviceStop;
    std::function<bool(const QByteArray&,quint64,QString&)> conditionalSegment;
    // Historical spool segments are self-describing and have no active
    // device-condition rule after a collector restart. The recording owner
    // still validates the current device session before accepting them.
    std::function<bool(const QByteArray&,quint64,QString&)> conditionalRecoveredSegment;
    void setTarget(QString buildId,QString identity);
    void disconnectTarget();
    void emitRecordingConfig();
    void stopConditional(const QString &reason=QStringLiteral("录制停止"));
    // Request persisted device-side condition segments on the point channel.
    // GET payloads are validated and passed through conditionalSegment.
    void requestConditionSpoolList();
    void requestConditionSpoolGet(quint64 afterOrdinal=0,int limit=64,
                                  int maxBytes=256*1024);
    void requestConditionSpoolDiscover();
    // Schedule one discovery after a verified monitoring-session recovery.
    // The user still chooses a session before historical payload is fetched.
    void scheduleConditionSpoolDiscover();
    void requestConditionSpoolGetSession(const QString &sessionNonce,
                                         quint64 afterOrdinal=0,int limit=64,
                                         int maxBytes=256*1024);
    void clearConditionSpool();
    bool busy() const;
    void stop();
private:
    struct Impl;
    std::unique_ptr<Impl> d;
};
} // namespace monitor
