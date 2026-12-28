#pragma once

#include "fast_history.h"
#include "frame_history.h"
#include "live_model.h"
#include "point_history.h"
#include "point_group.h"
#include "replay_source.h"
#include <QHash>
#include <QSet>
#include <QStringList>
#include <QVector>

namespace monitor {

struct ReplayDecodeStats {
    int snapshots=0;
    int fastBlocks=0;
    int pointFrames=0;
    int pointEvents=0;
    int pointSamples=0;
    int conditionSegments=0;
    int configs=0;
    int gaps=0;
    int invalid=0;
    int frameRows=0;
    QStringList errors;
};

struct ReplayEntryState {
    int snapshots=0,fastBlocks=0,pointFrames=0,pointEvents=0,pointSamples=0;
    int configs=0,conditionSegments=0,gaps=0,invalid=0;
    quint64 fastSamples=0,fastMissed=0,processCount=0,threadCount=0;
    double fastRate=0,cpu=0,memoryGB=0;
    QString arch,collectorVersion;
    QStringList fastVariables;
    bool hasSystem=false;
};

struct ReplaySourceSite {
    QString path;
    int line=0;
    QString instruction;
};

// Replays validation paths without inventing missing acquisition plans. Fast
// Watch blocks are decoded only after recorded catalog and FAST-plan records
// have established their schema. Point JSON stays raw until a matching point
// plan is available.
class ReplayDecoder final {
public:
    ReplayDecodeStats decode(const ReplaySource &source,const QString &expectedArch={});
    const ReplayDecodeStats &stats() const {return stats_;}
    QString statusAt(int index) const {return statuses_.value(index);}
    const LiveModel &system() const {return system_;}
    const FastHistory &fast() const {return fast_;}
    const QHash<QString,PointHistory> &pointHistories() const {return pointHistories_;}
    const QHash<QString,QString> &pointSites() const {return pointSites_;}
    const QHash<QString,ReplaySourceSite> &sourceSites() const {return sourceSites_;}
    PointGroup pointGroup() const;
    const FrameHistory &frames() const {return frames_;}
    const QStringList &frameTags() const {return frameTags_;}
    QString frameStatus() const {return frameStatus_;}
    const ReplayEntryState &stateAt(int index) const {return states_.at(index);}

private:
    bool applyConfig(const QJsonObject &object,QString &status);
    bool applyPoint(const QJsonObject &object,QString &status);
    bool rebuildFrames();
    struct FrameLaneSpec { QString tag; int keyId=-1; int qualifierId=-1; };
    ReplayDecodeStats stats_;
    QVector<QString> statuses_;
    QVector<ReplayEntryState> states_;
    LiveModel system_;
    FastHistory fast_;
    QHash<QString,int> pointEvery_;
    QHash<QString,int> pointFields_;
    QHash<QString,quint64> pointOffsets_;
    QHash<QString,QList<int>> pointSelectedIds_;
    QSet<QString> pointFieldsReady_;
    QHash<QString,PointHistory> pointHistories_;
    QHash<QString,QString> pointSites_;
    QHash<QString,ReplaySourceSite> sourceSites_;
    QHash<QString,QList<PointField>> pointFieldsCatalog_;
    QList<FrameLaneSpec> frameLaneSpecs_;
    FrameHistory frames_;
    QStringList frameTags_;
    QString frameStatus_;
    QString frameBuildId_;
    QString pointBuildId_;
    QString arch_;
};

} // namespace monitor
