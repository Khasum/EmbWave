#pragma once

#include "frame_history.h"
#include "point_group.h"
#include <QDialog>
#include <functional>

class QComboBox;
class QLabel;
class QTableWidget;

namespace monitor {

class FrameCompareDialog final : public QDialog {
public:
    FrameCompareDialog(QWidget *parent,const PointGroup &group,
                       const QList<FrameRow> &rows,const QStringList &tags,
                       quint64 first=0,quint64 second=0);
    std::function<void(quint64,int)> locate;
    // Notify a live timeline whenever the selected comparison pair changes.
    std::function<void(quint64,quint64,int)> comparisonChanged;
    void syncComparison();

private:
    const PointGroup &group_;
    QList<FrameRow> rows_;
    QStringList tags_;
    QComboBox *first_=nullptr,*second_=nullptr,*zero_=nullptr;
    QLabel *warning_=nullptr;
    QTableWidget *table_=nullptr;
    void render();
};

} // namespace monitor
