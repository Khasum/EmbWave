#pragma once

#include "point_history.h"

#include <QHash>
#include <map>
#include <optional>
#include <set>
#include <limits>
#include <vector>

namespace monitor {

// Indices refer to the captured values in this run, not the DWARF catalog.
struct FrameLane {
    QString tag;
    int key=-1,qualifier=-1;
};

struct FrameHit {
    quint64 ordinal,ns;
};

struct FrameRow {
    quint64 id=0;
    QString key,qualifier;
    QList<QList<FrameHit>> hits;
    quint64 firstNs=0,lastNs=0;
    bool reordered=false;

    bool missing() const;
    bool ambiguous() const;
    bool reversed() const;
    bool complete() const;
    std::optional<quint64> duration(int from,int to) const;
};

// One successful capture group and one ordered list of stages. Append each
// point's verified records in ordinal order. Different points may interleave
// arbitrarily. Original sample values remain owned by their PointHistory.
class FrameHistory {
public:
    static constexpr int capacity=4096;
    bool reset(const QList<FrameLane> &lanes={});
    void append(const QString &tag,const PointEvent &event);
    const QList<FrameLane> &lanes() const {return lanes_;}
    QList<quint64> recent(int limit=capacity) const;
    // Return copies in ascending device-time order. A zero bound is open.
    // The limit is applied to the newest rows in the requested interval.
    QList<FrameRow> window(quint64 firstNs=0, quint64 lastNs=0,
                           int limit=capacity) const;
    const FrameRow *find(quint64 id) const;
    quint64 locate(const QString &tag,quint64 ordinal) const;
    quint64 invalid() const {return invalid_;}
    quint64 evicted() const {return evicted_;}

private:
    using Key=QPair<QString,QString>;
    struct Stream {
        quint64 latest=0;
        std::map<quint64,quint64> byOrdinal;
    };
    QList<FrameLane> lanes_;
    QHash<QString,int> indices_;
    std::vector<Stream> streams_;
    QHash<Key,quint64> byKey_;
    std::map<quint64,FrameRow> rows_;
    std::set<std::pair<quint64,quint64>> byTime_; // earliest device ns, id
    quint64 serial_=0,invalid_=0,evicted_=0,cutoffNs_=0;

    void erase(quint64 id);
};
} // namespace monitor
