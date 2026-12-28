#include "point_history.h"
#include <QJsonArray>
#include <algorithm>
#include <cmath>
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

bool parsePointFields(const QJsonObject &o,QList<PointField> &out,QString &note) {
    if (o["type"]!="locals" || !o["fields"].isArray() || !o["note"].isString()) return false;
    const auto entries=o["fields"].toArray();
    if (entries.size()>256 || o["note"].toString().size()>2048) return false;
    QList<PointField> result;
    for (const auto &item:entries) {
        const auto obj=item.toObject();
        for (const auto key:{"name","type","location","reason","kind"})
            if (!obj[key].isString() || obj[key].toString().size()>512) return false;
        PointField f{obj["id"].toInt(-1),obj["name"].toString(),obj["type"].toString(),
            obj["location"].toString(),obj["reason"].toString(),obj["kind"].toString(),obj["bytes"].toInt(-1)};
        if (f.id!=result.size() || f.name.isEmpty() || f.bytes<0) return false;
        if (f.reason.isEmpty() && (f.location.isEmpty() || f.type.isEmpty() ||
            f.kind.size()!=1 || !QStringLiteral("iufb").contains(f.kind) ||
            (f.bytes!=1 && f.bytes!=2 && f.bytes!=4 && f.bytes!=8) ||
            (f.kind=="f" && f.bytes<4) || (f.kind=="b" && f.bytes!=1))) return false;
        result.append(std::move(f));
    }
    out=std::move(result);
    note=o["note"].toString();
    return true;
}

bool PointHistory::append(const QJsonObject &o,bool final) {
    quint64 hits,lost,throttled;
    if (finished_ || every_<1 || every_>1000000 || fields_<0 || fields_>8 ||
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
        if (row.size()!=(fields_?3:2)) return false;
        const int cpu=row[1].toInt(-1);
        quint64 ns;
        if (cpu<0 || cpu>1048575 || !counter(row[0],ns) || !ns || ns<prev) return false;
        PointEvent event{received_+quint64(batch.size())+1,ns,prev?ns-prev:0,cpu,{}};
        if (fields_) {
            const auto values=row[2].toArray();
            if (values.size()!=fields_) return false;
            for (const auto &v:values) {
                if (v.isNull()) {event.values.append(QString{});continue;}
                const auto s=v.toString();
                bool ok=false;
                if (s.isEmpty() || s.size()>48 || s.trimmed()!=s ||
                    !std::isfinite(s.toDouble(&ok)) || !ok) return false;
                event.values.append(s); // Watch preserves all digits, including unsigned 64-bit values.
            }
        }
        batch.append(std::move(event));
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
