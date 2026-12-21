#pragma once

#include "monitor.h"
#include <QColor>
#include <QWidget>
#include <functional>

namespace monitor {

struct Series {
    QString label;
    QColor color;
    QVector<double> values;
    double ageSeconds = 0; // On a shared time axis, the last point can precede "now".
};

class Trend final : public QWidget {
public:
    explicit Trend(QWidget *parent = nullptr);
    void setData(QString title, QString reading, QList<Series> lines,
                 double low, double high, QString unit = QString(), int windowSeconds = 60);
protected:
    void paintEvent(QPaintEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void leaveEvent(QEvent *) override;
private:
    QString title_, reading_, unit_;
    QList<Series> lines_;
    double low_ = 0, high_ = 100;
    double cursor_ = -1;
    int seconds_ = 60;
    void shareCursor(double fraction);
};

inline const QColor blue("#469eff"), violet("#b28cff"), teal("#10cbbb"), amber("#ffb54a");

class ProcessPage : public QWidget {
public:
    explicit ProcessPage(QWidget *parent = nullptr);
    void refresh(const Snapshot &snapshot, int currentDevice);
    void selectProcess(int pid);
    QSet<ProcessKey> tracked(int deviceIndex) const;
    std::function<void()> trackingChanged;
    std::function<void(int, const Process &)> addToDashboard;
    std::function<void(int, const Process &, int, int)> addMetric;
private:
    struct Impl;
    Impl *ui_;
};

class DashboardPage : public QWidget {
public:
    explicit DashboardPage(QWidget *parent = nullptr);
    void refresh(const Snapshot &snapshot, int workspace);
    void addProcess(int device, const Process &process, int metric = 0);
    QSet<ProcessKey> tracked(int deviceIndex) const;
    std::function<void()> trackingChanged;
    void forgetDevice(int index, bool removed);
    QString cadence() const;
private:
    struct Impl;
    Impl *ui_;
};

class OverviewPage : public QWidget {
public:
    explicit OverviewPage(QWidget *parent = nullptr);
    void refresh(const Snapshot &snapshot, int currentDevice);
    std::function<void(int)> changeDevice;
    std::function<void(int, QString)> changeInterface;
    std::function<void(int)> showProcess;
private:
    struct Impl;
    Impl *ui_;
};
} // namespace monitor
