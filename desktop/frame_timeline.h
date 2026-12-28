#pragma once

#include "frame_history.h"
#include <QWidget>
#include <functional>

namespace monitor {

class FrameTimeline final : public QWidget {
public:
    explicit FrameTimeline(QWidget *parent=nullptr);
    void setFrame(const QStringList &tags,const FrameRow *row,int selected);
    std::function<void(int)> picked;

protected:
    void paintEvent(QPaintEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
    void wheelEvent(QWheelEvent *) override;

private:
    QStringList tags_;
    FrameRow frame_;
    int selected_=-1,first_=1,visible_=0;
    QList<QPair<QRectF,int>> targets_;
};

} // namespace monitor
