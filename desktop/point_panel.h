#pragma once
#include "ssh_transport.h"
#include <QObject>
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
    void setTarget(QString buildId,QString identity);
    void disconnectTarget();
    bool busy() const;
    void stop();
private:
    struct Impl;
    std::unique_ptr<Impl> d;
};
} // namespace monitor
