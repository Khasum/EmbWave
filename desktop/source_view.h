#pragma once

#include "source_transport.h"

#include <QWidget>
#include <memory>

namespace monitor {

// Browsing and address preview only. This pane cannot install probes.
class SourceView final : public QWidget {
public:
    explicit SourceView(QWidget *parent = nullptr);
    ~SourceView() override;
    void setTarget(QString exe, QString debugFile, QString buildId, SourceFetch fetch,
                   QString deviceId = {});
    void clearTarget();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace monitor
