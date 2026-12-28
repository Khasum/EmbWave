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
    // Called on the GUI thread before a point-channel JSON frame is parsed.
    // Recording consumers should copy or enqueue immediately.
    std::function<void(const QByteArray&)> rawEvent;
    void setTarget(QString buildId,QString identity);
    void disconnectTarget();
    bool busy() const;
    void stop();
private:
    struct Impl;
    std::unique_ptr<Impl> d;
};
} // namespace monitor
