#pragma once

#include "monitor.h"

#include <QList>
#include <QString>
#include <QStringList>
#include <optional>

namespace monitor {

enum class ResourceTrackKind {
    CpuTotal,
    MemoryUsed,
    NetworkRx,
    NetworkTx,
    CollectorCpu,
    CollectorMemory,
    CoreCpu
};

enum class TrackPrecision {
    ExactDeviceTimestamp,
    InferredCadence,
    PcReceiptTimestamp,
    Unavailable
};

struct ResourcePoint {
    quint64 deviceNs=0;
    quint64 receivedNs=0;
    double value=missingReading;
    bool valid=false;
};

struct ResourceTrack {
    QString id;
    QString label;
    QString unit;
    ResourceTrackKind kind=ResourceTrackKind::CpuTotal;
    QString core;
    TrackPrecision precision=TrackPrecision::Unavailable;
    bool complete=false;
    QList<ResourcePoint> points;
    QString note;
};

struct SchedulerEvent {
    quint64 startNs=0;
    quint64 endNs=0;
    int pid=0;
    int tid=0;
    int cpu=-1;
    QString state;
    bool precise=true;
    QString source;
};

struct SchedulerTrack {
    bool supported=false;
    bool permissionDenied=false;
    QList<SchedulerEvent> events;
    QString status;
    QString precisionHint;
};

struct TimeDomainCheck {
    bool deviceClockAvailable=false;
    bool pcReceiptAvailable=false;
    bool rawClockAvailable=false;
    bool intervalComparable=false;
    bool epochComparable=false;
    bool resetDetected=false;
    int samples=0;
    double spanSec=0;
    double driftPpm=0;
    QString status;
    QString precisionHint;
};

QList<ResourceTrack> makeResourceTracks(const Device &device,int maxPoints=600);
SchedulerTrack makeSchedulerTrack(const QList<SchedulerEvent> &events,
                                  bool supported,bool permissionDenied=false);
TimeDomainCheck checkTimeDomains(const Device &device);
QString resourcePrecisionText(TrackPrecision precision);

} // namespace monitor
