#pragma once
#include <QMainWindow>

namespace monitor {
class Window final : public QMainWindow {
public:
    Window();
protected:
    void closeEvent(QCloseEvent *event) override;
private:
    struct Impl;
    Impl *ui_;
};
} // namespace monitor
