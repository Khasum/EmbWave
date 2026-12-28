#pragma once

#include "point_history.h"
#include "frame_history.h"
#include "source_view.h"
#include <QElapsedTimer>
#include <QMap>
#include <map>

namespace monitor {

// Draft settings may change after disarming. The recorded schema stays with
// the samples until the next successful start, including after a failed retry.
struct PointTrack {
    SourcePoint source;
    bool enabled=true, catalogued=false;
    int tid=0,every=1;
    QString start,thread,note;
    QList<PointField> fields,chosen;

    bool running=false,stopping=false;
    bool conditionDevice=false;
    quint64 pc=0;
    int recordedTid=0,recordedEvery=1;
    QString recordedThread,error;
    QList<PointField> capture;
    PointHistory history;
    std::optional<PointHistory> frozen;
    QElapsedTimer sinceRows,stopRequest;
    quint64 markers[2]={};
    int cursor=0;
    qint64 viewEnd=0;

    void begin(quint64 address);
    const PointHistory &displayed() const {return frozen?*frozen:history;}
};

struct SlotReading {
    int available;
    bool capped;
};

class PointGroup {
    QMap<QString,quint64> pending;
public:
    static constexpr int limit=16;
    std::map<QString,PointTrack> tracks;
    QMap<int,SlotReading> budget;
    FrameHistory frames;
    QString nextTag() const;
    PointTrack *find(const QString &tag);
    int running() const;
    QMap<int,int> demand() const;
    QString validate(bool checkBudget) const;
    QByteArray command(const QString &build) const;
    // Do not clear the last recording on partial acknowledgements.
    bool acknowledge(const QJsonObject &obj);
    bool begin(int count,const QList<FrameLane> &lanes={});
    bool ingest(const QJsonObject &obj);
    void interrupt(const QString &reason);
};
} // namespace monitor
