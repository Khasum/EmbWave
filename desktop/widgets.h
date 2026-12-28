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
    QString origin{}; // Source name, without the changing value or status.
};

class Trend final : public QWidget {
public:
    explicit Trend(QWidget *parent = nullptr);
    void setData(QString title, QString reading, QList<Series> lines,
                 double low, double high, QString unit = QString(), int windowSeconds = 60);
    void setDashboardStyle(bool legend, bool grid, bool editing, bool selected);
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
    bool dashboard_ = false, legend_ = true, grid_ = true, editing_ = false, selected_ = false;
    int legendRows() const;
    QRectF plotRect() const;
    void drawHeader(QPainter &p, bool light) const;
    void shareCursor(double fraction);
};

inline const QColor blue("#469eff"), violet("#b28cff"), teal("#10cbbb"), amber("#ffb54a");

class ProcessPage : public QWidget {
public:
    explicit ProcessPage(QWidget *parent = nullptr);
    void refresh(const Snapshot &snapshot, int currentDevice);
    void selectProcess(int pid);
    void setWorkspaces(const QStringList &names);
    QSet<ProcessKey> tracked(int deviceIndex) const;
    std::function<void()> trackingChanged;
    std::function<void(int, const Process &)> addToDashboard;
    std::function<void(int, const Process &)> watchProcess;
    std::function<void(int, const Process &)> debugProcess;
    std::function<void(int, const Process &, int, int)> addMetric;
private:
    struct Impl;
    Impl *ui_;
};

class DashboardPage : public QWidget {
public:
    explicit DashboardPage(QWidget *parent = nullptr);
    void initialize(const Snapshot &snapshot, const QString &file);
    void refresh(const Snapshot &snapshot);
    bool activate(int workspace);
    bool requestLeave();
    QStringList workspaceNames() const;
    QStringList references(const QString &device) const;
    int currentWorkspace() const;
    void addProcess(int device, const Process &process, int metric = 0);
    QSet<ProcessKey> tracked(int deviceIndex) const;
    std::function<void()> trackingChanged;
    std::function<void()> workspacesChanged;
    std::function<void(bool)> editingChanged;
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
