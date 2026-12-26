#pragma once

#include <QColor>
#include <QVector>
#include <QWidget>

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

protected:
    void paintEvent(QPaintEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void leaveEvent(QEvent *) override;

private:
    QList<WatchTrace> traces_;
    int windowMs_ = 10000;
    bool stacked_ = true;
    QPointF mouse_{-1,-1};
};

} // namespace monitor
