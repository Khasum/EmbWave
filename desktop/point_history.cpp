#include "point_history.h"
#include <QJsonArray>
#include <algorithm>
#include <limits>

namespace monitor {
namespace {
bool counter(QJsonValue field, quint64 &n) {
    const auto s=field.toString();
    bool ok=false;
    n=s.toULongLong(&ok);
    return ok && QString::number(n)==s;
}
}

bool PointHistory::append(const QJsonObject &o,bool final) {
    quint64 hits,lost,throttled;
    if (finished_ || every_<1 || every_>1000000 ||
        !counter(o["hits"],hits) || !counter(o["lost"],lost) || !counter(o["throttle"],throttled) ||
        hits<hits_ || lost<lost_ || throttled<throttled_) return false;
    const auto array=o["events"].toArray();
    if ((!o["events"].isArray() && !(final && !o.contains("events"))) || array.size()>256 ||
        received_>std::numeric_limits<quint64>::max()-quint64(array.size())) return false;
    // Validate a whole batch before publishing any part. Equal timestamps
    // are distinct events, identified by arrival ordinal, never deduplicated.
    quint64 prev=events_.empty()?0:events_.back().ns;
    QList<PointEvent> batch;
    batch.reserve(array.size());
    for (const auto &item:array) {
        const auto row=item.toArray();
        if (row.size()!=2) return false;
        const int cpu=row[1].toInt(-1);
        quint64 ns;
        if (cpu<0 || cpu>1048575 || !counter(row[0],ns) || !ns || ns<prev) return false;
        batch.append({received_+quint64(batch.size())+1,ns,prev?ns-prev:0,cpu});
        prev=ns;
    }
    const quint64 total=received_+quint64(batch.size());
    // During capture the hardware counter can lead records still in flight.
    // Only a disabled, drained event is final enough for reconciliation.
    if (final && total>hits/every_) return false;
    for (const auto &e:batch) {
        if (!origin_) origin_=e.ns;
        events_.push_back(e);
        if (events_.size()>capacity) events_.pop_front();
    }
    hits_=hits;
    received_=total;
    lost_=final?std::max(lost,hits/every_-total):lost;
    throttled_=throttled;
    finished_=final;
    return true;
}
} // namespace monitor
