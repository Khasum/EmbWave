#pragma once
#include <QMainWindow>

namespace monitor {
class Window final : public QMainWindow {
public:
    Window();
private:
    struct Impl;
    Impl *ui_;
};
} // namespace monitor
