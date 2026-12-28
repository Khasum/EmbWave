#include "frame_history.h"

#include <algorithm>

namespace monitor {
namespace {
// Accept the collector's canonical i64/u64 representation. A decimal string
// can identify a frame even when the next integer maps to the same double.
bool integer(const QString &s) {
    if (s.isEmpty() || s.size()>20) return false;
    bool ok=false;
    const auto normalized=s.startsWith('-')?QString::number(s.toLongLong(&ok)):
        QString::number(s.toULongLong(&ok));
    return ok && normalized==s;
}
}

bool FrameRow::missing() const {
    return std::any_of(hits.cbegin(),hits.cend(),[](const auto &v){return v.isEmpty();});
}

bool FrameRow::ambiguous() const {
    return std::any_of(hits.cbegin(),hits.cend(),[](const auto &v){return v.size()>1;});
}

bool FrameRow::reversed() const {
    quint64 prior=0;
    for (const auto &v:hits) if (v.size()==1) {
        if (v.front().ns<prior) return true;
        prior=v.front().ns;
    }
    return false;
}

bool FrameRow::complete() const {
    return hits.size()>=2 && !missing() && !ambiguous() && !reversed();
}

std::optional<quint64> FrameRow::duration(int from,int to) const {
    // A missing intermediate stage does not obscure two known endpoints.
    if (from<0 || to<from || to>=hits.size()) return {};
    const auto &a=hits.at(from),&b=hits.at(to);
    if (a.size()!=1 || b.size()!=1 || b.front().ns<a.front().ns) return {};
    return b.front().ns-a.front().ns;
}

bool FrameHistory::reset(const QList<FrameLane> &lanes) {
    FrameHistory next;
    next.serial_=serial_; // Old UI selections must never address a new run.
    if (!lanes.empty()) {
        if (lanes.size()<2 || lanes.size()>16) return false;
        const bool qualified=lanes.front().qualifier>=0;
        for (const auto &lane:lanes) {
            if (lane.tag.isEmpty() || next.indices_.contains(lane.tag) ||
                lane.key<0 || lane.key>=8 || lane.qualifier==lane.key ||
                lane.qualifier< -1 || lane.qualifier>=8 || (lane.qualifier>=0)!=qualified)
                return false;
            next.indices_.insert(lane.tag,int(next.indices_.size()));
        }
        next.lanes_=lanes;
        next.streams_.resize(lanes.size());
    }
    *this=std::move(next);
    return true;
}

void FrameHistory::erase(quint64 id) {
    const auto it=rows_.find(id);
    const auto &row=it->second;
    for (int i=0;i<row.hits.size();++i)
        for (const auto &hit:row.hits.at(i)) streams_[i].byOrdinal.erase(hit.ordinal);
    byTime_.erase({row.firstNs,id});
    byKey_.remove({row.key,row.qualifier});
    rows_.erase(it);
    ++evicted_;
}

void FrameHistory::append(const QString &tag,const PointEvent &event) {
    const int i=indices_.value(tag,-1);
    if (i<0) return;
    auto &stream=streams_[i];
    if (!event.ordinal) {++invalid_;return;}
    if (event.ordinal<=stream.latest) return;
    stream.latest=event.ordinal;
    // Expiring a duplicate must never turn an ambiguous hit into a unique
    // match. Drop the row unless at least two candidates will remain.
    // This also bounds memory for a target reporting a constant key forever.
    while (!stream.byOrdinal.empty() &&
           event.ordinal-stream.byOrdinal.begin()->first>=PointHistory::capacity) {
        const auto oldest=stream.byOrdinal.begin();
        auto &row=rows_.at(oldest->second);
        auto &candidates=row.hits[i];
        if (candidates.size()<=2) {
            erase(row.id);
            continue;
        }
        const auto removed=candidates.front().ns;
        stream.byOrdinal.erase(oldest);
        candidates.removeFirst();
        if (removed==row.firstNs) {
            byTime_.erase({removed,row.id});
            row.firstNs=row.lastNs;
            for (const auto &v:row.hits)
                if (!v.empty()) row.firstNs=std::min(row.firstNs,v.front().ns);
            byTime_.emplace(row.firstNs,row.id);
        }
    }

    const auto &lane=lanes_.at(i);
    const Key key{event.values.value(lane.key),
                  lane.qualifier>=0?event.values.value(lane.qualifier):QString{}};
    if (!event.ns || !integer(key.first) || (lane.qualifier>=0 && !integer(key.second))) {
        ++invalid_;
        return;
    }
    auto id=byKey_.value(key);
    if (event.ns<cutoffNs_) {
        // A late constituent older than the retained window cannot be
        // reconciled safely with a newer use of the same business key.
        if (id) erase(id);
        return;
    }
    if (!id) {
        id=++serial_;
        auto &row=rows_[id];
        row.id=id;
        row.key=key.first;
        row.qualifier=key.second;
        row.hits.resize(lanes_.size());
        row.firstNs=event.ns;
        byTime_.emplace(event.ns,id);
        byKey_.insert(key,id);
    }
    auto &row=rows_.at(id);
    if (event.ns<row.firstNs) {
        byTime_.erase({row.firstNs,id});
        row.firstNs=event.ns;
        byTime_.emplace(row.firstNs,id);
    }
    if (event.ns<row.lastNs) row.reordered=true;
    row.lastNs=std::max(row.lastNs,event.ns);
    row.hits[i].append({event.ordinal,event.ns});
    stream.byOrdinal.emplace(event.ordinal,id);
    if (rows_.size()>capacity) {
        const auto [ns,oldest]=*byTime_.begin();
        cutoffNs_=ns;
        erase(oldest);
    }
}

QList<quint64> FrameHistory::recent(int limit) const {
    QList<quint64> ids;
    if (limit<=0) return ids;
    ids.reserve(std::min(limit,int(rows_.size())));
    for (auto it=byTime_.rbegin();it!=byTime_.rend() && ids.size()<limit;++it)
        ids.append(it->second);
    return ids;
}

QList<FrameRow> FrameHistory::window(quint64 firstNs, quint64 lastNs, int limit) const {
    QList<FrameRow> rows;
    if (limit<=0 || rows_.empty()) return rows;
    const auto begin=firstNs?byTime_.lower_bound({firstNs,0}):byTime_.begin();
    const auto end=lastNs?byTime_.upper_bound({lastNs,std::numeric_limits<quint64>::max()}):byTime_.end();
    for (auto it=begin;it!=end;++it) {
        const auto row=rows_.find(it->second);
        if (row!=rows_.end()) rows.append(row->second);
    }
    if (rows.size()>limit)
        rows=rows.mid(rows.size()-limit);
    return rows;
}

const FrameRow *FrameHistory::find(quint64 id) const {
    const auto it=rows_.find(id);
    return it==rows_.end()?nullptr:&it->second;
}

quint64 FrameHistory::locate(const QString &tag,quint64 ordinal) const {
    const int i=indices_.value(tag,-1);
    if (i<0) return 0;
    const auto &entries=streams_[i].byOrdinal;
    const auto it=entries.find(ordinal);
    return it==entries.end()?0:it->second;
}
} // namespace monitor
