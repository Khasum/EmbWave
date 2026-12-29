#pragma once

#include "batch_analysis.h"

#include <QDialog>
#include <functional>
#include <memory>

namespace monitor {

class BatchAnalysisDialog final : public QDialog {
public:
    BatchAnalysisDialog(const QList<FrameRow> &rows, const QStringList &tags,
                        QWidget *parent=nullptr);
    ~BatchAnalysisDialog() override;
    std::function<void(quint64)> framePicked;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace monitor


\r\n