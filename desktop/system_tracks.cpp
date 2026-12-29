#include "system_tracks.h"

#include <algorithm>
#include <cmath>

namespace monitor {
namespace {

struct HistoryView {
    const QVector<double> *values=nullptr;
    QString id,label,unit;
    ResourceTrackKind kind=ResourceTrackKind::CpuTotal;
    QString core;
    bool complete=true;
};

QList<ResourcePoint> pointsFor(const Device &device,const QVector<double> &values,int maxPoints)
{
    QList<ResourcePoint> points;
    if (values.isEmpty() || maxPoints<=0) return points;
    const int count=std::min(int(values.size()),maxPoints);
    const int offset=values.size()-count;
    const quint64 cadence=quint64(std::max(1,device.intervalMs))*1000000ULL;
    for (int i=0;i<count;++i) {
        const int index=offset+i;
        ResourcePoint point;
        const quint64 back=quint64(values.size()-1-index)*cadence;
        point.deviceNs=device.deviceNs>=back?device.deviceNs-back:0;
        point.receivedNs=device.receivedNs>=back?device.receivedNs-back:0;
        point.value=values.at(index);
        point.valid=std::isfinite(point.value) && point.deviceNs!=0;
        points.append(point);
    }
    return points;
}

} // namespace

QString resourcePrecisionText(TrackPrecision precision)
{
    switch (precision) {
    case TrackPrecision::ExactDeviceTimestamp: return QStringLiteral("设备单调时间戳");
    case TrackPrecision::InferredCadence: return QStringLiteral("按采样周期推算");
    case TrackPrecision::PcReceiptTimestamp: return QStringLiteral("PC 收包时间");
    case TrackPrecision::Unavailable: return QStringLiteral("不可用");
    }
    return QStringLiteral("未知");
}

QList<ResourceTrack> makeResourceTracks(const Device &device,int maxPoints)
{
    QList<ResourceTrack> tracks;
    const auto add=[&](const HistoryView &view) {
        if (!view.values || view.values->isEmpty()) return;
        ResourceTrack track;
        track.id=view.id;
        track.label=view.label;
        track.unit=view.unit;
        track.kind=view.kind;
        track.core=view.core;
        track.complete=view.complete;
        track.precision=device.deviceNs?TrackPrecision::InferredCadence:TrackPrecision::Unavailable;
        track.points=pointsFor(device,*view.values,maxPoints);
        track.note=track.precision==TrackPrecision::InferredCadence
            ? QStringLiteral("历史数组没有逐点时间戳，位置按设备采样周期推算")
            : QStringLiteral("缺少设备单调时间戳");
        tracks.append(std::move(track));
    };
    add({&device.cpuHistory,"cpu.total","整机 CPU","%",ResourceTrackKind::CpuTotal,{},device.cpuComplete});
    add({&device.memoryHistory,"memory.used","已用内存","GB",ResourceTrackKind::MemoryUsed,{},true});
    add({&device.rxHistory,"network.rx","网络接收","MB/s",ResourceTrackKind::NetworkRx,{},device.networkComplete});
    add({&device.txHistory,"network.tx","网络发送","MB/s",ResourceTrackKind::NetworkTx,{},device.networkComplete});
    for (auto it=device.coreHistories.cbegin();it!=device.coreHistories.cend();++it)
        add({&it.value(),"cpu.core."+it.key(),"核心 "+it.key(),"%",ResourceTrackKind::CoreCpu,it.key(),device.cpuComplete});
    if (std::isfinite(device.collectorCpu)) {
        ResourceTrack track;
        track.id="collector.cpu"; track.label="采集器 CPU"; track.unit="%";
        track.kind=ResourceTrackKind::CollectorCpu;
        track.precision=device.deviceNs?TrackPrecision::ExactDeviceTimestamp:TrackPrecision::Unavailable;
        track.points={{device.deviceNs,device.receivedNs,device.collectorCpu,true}};
        track.complete=true;
        track.note=QStringLiteral("当前快照值，没有独立历史序列");
        tracks.append(std::move(track));
    }
    if (std::isfinite(device.collectorMiB)) {
        ResourceTrack track;
        track.id="collector.memory"; track.label="采集器 RSS"; track.unit="MiB";
        track.kind=ResourceTrackKind::CollectorMemory;
        track.precision=device.deviceNs?TrackPrecision::ExactDeviceTimestamp:TrackPrecision::Unavailable;
        track.points={{device.deviceNs,device.receivedNs,device.collectorMiB,true}};
        track.complete=true;
        track.note=QStringLiteral("当前快照值，没有独立历史序列");
        tracks.append(std::move(track));
    }
    return tracks;
}

SchedulerTrack makeSchedulerTrack(const QList<SchedulerEvent> &events,
                                  bool supported,bool permissionDenied)
{
    SchedulerTrack track;
    track.supported=supported;
    track.permissionDenied=permissionDenied;
    track.events=events;
    if (permissionDenied) {
        track.status=QStringLiteral("CPU 调度事件权限不足");
        track.precisionHint=QStringLiteral("请授予 perf 调度事件权限，当前不显示调度轨道");
    } else if (!supported) {
        track.status=QStringLiteral("当前设备未提供 CPU 调度事件");
        track.precisionHint=QStringLiteral("业务阶段时间仍可用，但不能推断实际运行、就绪或阻塞区间");
    } else if (events.isEmpty()) {
        track.status=QStringLiteral("已启用调度轨道，当前时间窗没有事件");
        track.precisionHint=QStringLiteral("空轨道不代表线程没有运行");
    } else {
        track.status=QStringLiteral("CPU 调度事件");
        track.precisionHint=QStringLiteral("运行区间来自内核调度事件，和业务经过时间分开显示");
    }
    return track;
}

SchedulerTrack makeSchedulerTrack(const Device &device)
{
    const auto &info=device.scheduler;
    auto track=makeSchedulerTrack(info.events,info.supported,info.permissionDenied);
    track.backend=info.backend;
    track.lostEvents=info.lostEvents;
    track.parseErrors=info.parseErrors;
    track.eventsSeen=info.eventsSeen;
    if (!info.status.isEmpty()) track.status=info.status;
    if (!track.backend.isEmpty()) track.status += QStringLiteral(" · 后端 ")+track.backend;
    if (track.eventsSeen)
        track.status += QStringLiteral(" · 读到 %1 个 sched_switch").arg(track.eventsSeen);
    if (track.lostEvents || track.parseErrors) {
        track.status += QStringLiteral(" · 丢失 %1 · 解析错误 %2")
            .arg(track.lostEvents).arg(track.parseErrors);
        track.precisionHint += QStringLiteral("；事件流存在丢失或解析错误，时间线可能不完整");
    }
    return track;
}

TimeDomainCheck checkTimeDomains(const Device &device)
{
    TimeDomainCheck result;
    result.deviceClockAvailable=device.deviceNs!=0;
    result.pcReceiptAvailable=device.receivedNs!=0 || device.lastSample.isValid();
    result.rawClockAvailable=device.rawNs!=0 || device.timing.monoVsRawPpm==device.timing.monoVsRawPpm;
    result.samples=device.timing.clockSamples;
    result.spanSec=device.timing.spanSec;
    result.driftPpm=device.timing.driftPpm;
    result.resetDetected=device.timing.resets>0;
    result.intervalComparable=result.deviceClockAvailable && result.pcReceiptAvailable && !result.resetDetected &&
        result.samples>=TimingTracker::minClockSamples && result.spanSec>=TimingTracker::minClockSeconds;
    result.epochComparable=false;
    if (!result.deviceClockAvailable) {
        result.status=QStringLiteral("设备单调时钟不可用");
        result.precisionHint=QStringLiteral("无法按设备时间排序资源轨道");
    } else if (result.resetDetected) {
        result.status=QStringLiteral("检测到时钟或会话重置");
        result.precisionHint=QStringLiteral("跨重置区间禁止计算延迟和漂移");
    } else if (!result.pcReceiptAvailable) {
        result.status=QStringLiteral("缺少 PC 收包时间");
        result.precisionHint=QStringLiteral("仅可显示设备域数据，不能评估收包延迟");
    } else if (result.samples< TimingTracker::minClockSamples || result.spanSec<TimingTracker::minClockSeconds) {
        result.status=QStringLiteral("时间域样本不足");
        result.precisionHint=QStringLiteral("当前只能做相对设备时间比较，漂移估计尚未稳定");
    } else {
        result.status=QStringLiteral("设备时间与 PC 收包时间可比较区间");
        result.precisionHint=QStringLiteral("两个时钟的绝对 epoch 不可比较，只比较区间和斜率");
    }
    if (!result.rawClockAvailable)
        result.precisionHint+=QStringLiteral("；CLOCK_MONOTONIC_RAW 不可用");
    return result;
}

} // namespace monitor
