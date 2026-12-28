#pragma once

#include <QJsonObject>
#include <QStringList>
#include <deque>

namespace monitor {
struct PointField {
    int id;
    QString name,type,location,reason,kind;
    int bytes;
    bool operator==(const PointField &) const = default;
};
bool parsePointFields(const QJsonObject &o,QList<PointField> &out,QString &note);

struct PointEvent {
    quint64 ordinal, ns, delta;
    int cpu;
    QStringList values; // Null strings denote unavailable fields, never zero.
};

class PointHistory {
public:
    explicit PointHistory(int every=1,int fields=0) : every_(every),fields_(fields) {}
    bool append(const QJsonObject &frame, bool final);
    const std::deque<PointEvent> &events() const {return events_;}
    quint64 origin() const {return origin_;}
    quint64 hits() const {return hits_;}
    quint64 filtered() const {return hits_-hits_/every_;}
    quint64 received() const {return received_;}
    quint64 missing() const {return lost_;}
    quint64 throttled() const {return throttled_;}
    bool finished() const {return finished_;}
    static constexpr size_t capacity=16384;
private:
    int every_,fields_;
    bool finished_=false;
    quint64 origin_=0,hits_=0,received_=0,lost_=0,throttled_=0;
    std::deque<PointEvent> events_;
};
} // namespace monitor
