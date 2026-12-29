#pragma once

#include "frame_history.h"
#include <QWidget>
#include <functional>

class QPainter;

namespace monitor {

class FrameTimeline final : public QWidget {
public:
    explicit FrameTimeline(QWidget *parent=nullptr);
    void setFrame(const QStringList &tags,const FrameRow *row,int selected);
    // Render the retained history on one device-time axis. The rows are
    // copied so the view remains stable while the live history is appended.
    void setFrames(const QStringList &tags,const QList<FrameRow> &rows,
                   quint64 selectedId,int selectedLane);
    // Optional Perfetto-like track labels. The index matches the stage index
    // in tags and is intentionally presentation-only metadata.
    void setTrackLabels(const QStringList &labels);
    void setTrackMode(bool on);
    bool trackMode() const {return trackMode_;}
    // Highlight the two frames currently being compared. These markers are
    // presentation-only and are cleared when the comparison dialog closes.
    void setComparison(quint64 baseId,quint64 otherId);
    std::function<void(int)> picked;
    std::function<void(quint64,int)> framePicked;

protected:
    void paintEvent(QPaintEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
    void wheelEvent(QWheelEvent *) override;

private:
    void paintContinuous(QPainter &);
    void paintTracks(QPainter &);
    enum class Mode { Single, Continuous };
    Mode mode_=Mode::Single;
    QStringList tags_;
    QStringList trackLabels_;
    FrameRow frame_;
    QList<FrameRow> frames_;
    quint64 selectedId_=0;
    int selected_=-1,first_=1,visible_=0;
    int frameFirst_=0,frameVisible_=0;
    bool trackMode_=false;
    int trackFirst_=0,trackVisible_=0;
    quint64 compareBase_=0,compareOther_=0;
    QList<QPair<QRectF,int>> targets_;
    QList<QPair<QRectF,QPair<quint64,int>>> frameTargets_;
};

} // namespace monitor
