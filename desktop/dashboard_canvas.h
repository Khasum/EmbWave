#pragma once

#include "dashboard_model.h"

namespace monitor::dash {

// The page owns the draft. The canvas only previews a gesture and emits a
// single grid change on release, even when new samples arrive during a drag.
class Canvas final : public QWidget {
public:
    explicit Canvas(QWidget *parent = nullptr);
    void display(const Workspace &ws, const Snapshot &snapshot, bool editing, int selected);
    void reveal(int index);

    std::function<void(int)> selectedChart, removeChart;
    std::function<void(int, QRect)> moveChart;
    std::function<void(const Source &, int, QPoint)> dropMetric;
private:
    struct Impl;
    Impl *ui_;
};

} // namespace monitor::dash
