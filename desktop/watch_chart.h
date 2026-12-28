#pragma once

#include <QColor>
#include <QVector>
#include <QWidget>
#include <functional>

namespace monitor {

// Points are ordered by the device's monotonic clock. A nonfinite reading
// marks a break; traces sharing a sample should share its timestamp too.
// An integer's decimal text survives conversion to double for coordinates.
struct WatchPoint { qint64 us; double value; QString exact{}; };
struct WatchTrace { QString name; QColor color; QVector<WatchPoint> points; };

class WatchChart final : public QWidget {
public:
    explicit WatchChart(QWidget *parent = nullptr);
    void setData(const QList<WatchTrace> &traces, int windowMs);
    void setStacked(bool stacked);
    bool stacked() const { return stacked_; }
    void setViewport(qint64 endUs, qint64 a=-1, qint64 b=-1);
    std::function<void(qint64,int)> selectTime;
    std::function<void(int)> zoom;

protected:
    void paintEvent(QPaintEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void leaveEvent(QEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
    void wheelEvent(QWheelEvent *) override;

private:
    QList<WatchTrace> traces_;
    int windowMs_ = 10000;
    bool stacked_ = true;
    QPointF mouse_{-1,-1};
    qint64 endUs_=0, cursors_[2]={-1,-1};
};

} // namespace monitor
