#pragma once

#include <QDialog>
#include <memory>

namespace monitor {
class ReplayDialog final : public QDialog {
public:
    explicit ReplayDialog(QString path,QWidget *parent=nullptr);
    ~ReplayDialog() override;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace monitor
