#pragma once
#include "session.h"
#include <QWidget>
#include <memory>

namespace monitor {
class DebugPage final : public QWidget {
public:
    explicit DebugPage(QWidget *parent=nullptr);
    ~DebugPage() override;
    void refresh(Session *device);
    void open(Session *device,const Process &target);
    void closeSession();
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace monitor
