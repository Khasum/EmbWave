#pragma once
#include "session.h"
#include <QByteArray>
#include <QWidget>
#include <functional>
#include <memory>

namespace monitor {
class DebugPage final : public QWidget {
public:
    explicit DebugPage(QWidget *parent=nullptr);
    ~DebugPage() override;
    void refresh(Session *device);
    void open(Session *device,const Process &target);
    void closeSession();
    void emitRecordingConfig();
    // Called on the GUI thread for each validated EWF1 batch after it is
    // ingested into FastHistory. Recording consumers should enqueue quickly.
    std::function<void(Session*,const QByteArray&,quint64)> rawFastBlock;
    // PointPanel uses the same recording owner as the Watch page.
    std::function<void(Session*,const QByteArray&,quint64)> rawPointEvent;
    // Low-rate catalog, capability and FAST-plan records for replay setup.
    std::function<void(Session*,const QByteArray&)> rawConfig;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace monitor
