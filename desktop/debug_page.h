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
    // Called on the GUI thread for each validated EWF1 batch before it is
    // ingested into FastHistory. Recording consumers should enqueue quickly.
    std::function<void(const QByteArray&)> rawFastBlock;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace monitor
