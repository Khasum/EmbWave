#pragma once

#include "dashboard_model.h"

namespace monitor::dash {

class Library final : public QWidget {
public:
    explicit Library(QWidget *parent = nullptr);
    void display(const QList<Source> &sources, const Chart *selected);
    void releaseCatalog();
    std::function<void(const Source &, bool overlay)> addMetric;
private:
    struct Impl;
    Impl *ui_;
};

class Inspector final : public QWidget {
public:
    explicit Inspector(QWidget *parent = nullptr);
    void display(int selected, const Chart *chart, const QList<Source> &sources);
    bool valid() const;
    std::function<void(const Chart &)> chartChanged;
    std::function<void()> removeChart;
    std::function<void(bool)> validityChanged;
private:
    struct Impl;
    Impl *ui_;
};

} // namespace monitor::dash
