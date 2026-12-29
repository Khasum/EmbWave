#pragma once

#include "system_tracks.h"
#include <QWidget>
#include <memory>

class QLabel;
class QTableWidget;

namespace monitor {

class ResourceTrackPanel final : public QWidget {
public:
    explicit ResourceTrackPanel(QWidget *parent=nullptr);
    void refresh(const Device &device);
    void setSchedulerTrack(const SchedulerTrack &track);

private:
    QLabel *timeStatus_=nullptr;
    QLabel *schedulerStatus_=nullptr;
    QLabel *precision_=nullptr;
    QTableWidget *tracks_=nullptr;
    SchedulerTrack scheduler_;
};

} // namespace monitor
