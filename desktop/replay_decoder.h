#pragma once

#include "fast_history.h"
#include "live_model.h"
#include "replay_source.h"
#include <QStringList>
#include <QVector>

namespace monitor {

struct ReplayDecodeStats {
    int snapshots=0;
    int fastBlocks=0;
    int pointFrames=0;
    int configs=0;
    int gaps=0;
    int invalid=0;
    QStringList errors;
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

private:
    bool applyConfig(const QJsonObject &object,QString &status);
    ReplayDecodeStats stats_;
    QVector<QString> statuses_;
    LiveModel system_;
    FastHistory fast_;
    QString arch_;
};

} // namespace monitor
