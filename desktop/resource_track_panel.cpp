#include "resource_track_panel.h"

#include <QHeaderView>
#include <QLabel>
#include <QTableWidget>
#include <QVBoxLayout>
#include <cmath>

namespace monitor {
namespace {
QLabel *label(const QString &text={},const char *name=nullptr) {
    auto *out=new QLabel(text);
    if (name) out->setObjectName(name);
    out->setTextFormat(Qt::PlainText);
    out->setWordWrap(true);
    return out;
}
QString number(double value,int digits=3) {
    return std::isfinite(value)?QString::number(value,'f',digits):QStringLiteral("—");
}
QString current(const ResourceTrack &track) {
    for (auto it=track.points.crbegin();it!=track.points.crend();++it)
        if (it->valid) return number(it->value,3)+" "+track.unit;
    return QStringLiteral("—");
}
QString range(const ResourceTrack &track) {
    double low=0,high=0; bool have=false;
    for (const auto &p:track.points) if (p.valid) {
        if (!have) low=high=p.value;
        else {low=std::min(low,p.value);high=std::max(high,p.value);}
        have=true;
    }
    return have?number(low)+" … "+number(high)+" "+track.unit:QStringLiteral("—");
}
}

ResourceTrackPanel::ResourceTrackPanel(QWidget *parent):QWidget(parent) {
    setObjectName("resourceTrackPanel");
    auto *layout=new QVBoxLayout(this);
    layout->setContentsMargins(4,4,4,4);
    layout->setSpacing(4);
    timeStatus_=label({},"resourceTimeStatus");
    timeStatus_->setToolTip("设备单调时间用于业务和资源的同设备排序。PC 收包时间仅用于链路到达诊断，不能替代设备事件时间。");
    layout->addWidget(timeStatus_);
    precision_=label({},"resourcePrecisionHint");
    layout->addWidget(precision_);
    schedulerStatus_=label({},"schedulerStatus");
    schedulerStatus_->setToolTip("没有内核 sched_switch 证据时，不显示线程实际运行、就绪或阻塞区间。");
    layout->addWidget(schedulerStatus_);
    tracks_=new QTableWidget;
    tracks_->setObjectName("resourceTracks");
    tracks_->setColumnCount(7);
    tracks_->setHorizontalHeaderLabels({"轨道","当前值","样本","范围","时间精度","完整性","说明"});
    tracks_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    tracks_->setSelectionBehavior(QAbstractItemView::SelectRows);
    tracks_->setAlternatingRowColors(true);
    tracks_->horizontalHeader()->setStretchLastSection(true);
    tracks_->horizontalHeader()->setSectionResizeMode(0,QHeaderView::ResizeToContents);
    tracks_->horizontalHeader()->setSectionResizeMode(1,QHeaderView::ResizeToContents);
    tracks_->horizontalHeader()->setSectionResizeMode(2,QHeaderView::ResizeToContents);
    tracks_->horizontalHeader()->setSectionResizeMode(3,QHeaderView::ResizeToContents);
    tracks_->horizontalHeader()->setSectionResizeMode(4,QHeaderView::ResizeToContents);
    tracks_->horizontalHeader()->setSectionResizeMode(5,QHeaderView::ResizeToContents);
    layout->addWidget(tracks_,1);
    refresh(Device{});
}

void ResourceTrackPanel::setSchedulerTrack(const SchedulerTrack &track) {
    scheduler_=track;
    schedulerStatus_->setText("CPU 调度轨道    "+track.status+"\n"+track.precisionHint);
}

void ResourceTrackPanel::refresh(const Device &device) {
    const auto time=checkTimeDomains(device);
    if (!device.sequence) {
        timeStatus_->setText("时间域    等待系统快照");
        precision_->setText("精度提示    尚无设备时间、PC 收包时间或 RAW 时钟样本");
    } else {
        timeStatus_->setText(QString("时间域    %1    ·    设备跨度 %2 s    ·    样本 %3    ·    漂移 %4 ppm")
            .arg(time.status).arg(number(time.spanSec,3)).arg(time.samples)
            .arg(number(time.driftPpm,1)));
        precision_->setText("精度提示    "+time.precisionHint);
    }
    if (!device.sequence) setSchedulerTrack(makeSchedulerTrack({},false));
    else {
        auto track=makeSchedulerTrack(device);
        if (track.supported && !track.events.isEmpty())
            track.status += QStringLiteral(" · 当前窗口 %1 个事件").arg(track.events.size());
        setSchedulerTrack(track);
    }
    const auto rows=makeResourceTracks(device);
    tracks_->setRowCount(0);
    for (const auto &track:rows) {
        const int row=tracks_->rowCount();
        tracks_->insertRow(row);
        tracks_->setItem(row,0,new QTableWidgetItem(track.label));
        tracks_->setItem(row,1,new QTableWidgetItem(current(track)));
        tracks_->setItem(row,2,new QTableWidgetItem(QString::number(track.points.size())));
        tracks_->setItem(row,3,new QTableWidgetItem(range(track)));
        tracks_->setItem(row,4,new QTableWidgetItem(resourcePrecisionText(track.precision)));
        tracks_->setItem(row,5,new QTableWidgetItem(track.complete?QStringLiteral("完整"):QStringLiteral("部分缺测")));
        tracks_->setItem(row,6,new QTableWidgetItem(track.note));
    }
    if (rows.isEmpty()) {
        tracks_->insertRow(0);
        tracks_->setItem(0,0,new QTableWidgetItem("系统资源"));
        tracks_->setItem(0,6,new QTableWidgetItem("等待设备系统快照"));
    }
}

} // namespace monitor
