#pragma once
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
    std::function<void()> stateChanged;
    // Called on the GUI thread after a point-channel JSON frame is decoded.
    // Recording consumers should copy or enqueue immediately.
    std::function<void(const QByteArray&,quint64)> rawEvent;
    std::function<void(const QByteArray&)> rawConfig;
    void setTarget(QString buildId,QString identity);
    void disconnectTarget();
    void emitRecordingConfig();
    bool busy() const;
    void stop();
private:
    struct Impl;
    std::unique_ptr<Impl> d;
};
} // namespace monitor
