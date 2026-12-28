#pragma once

#include <QJsonObject>
#include <deque>

namespace monitor {
struct PointEvent {
    quint64 ordinal, ns, delta;
    int cpu;
};

class PointHistory {
public:
    explicit PointHistory(int every=1) : every_(every) {}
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
    int every_;
    bool finished_=false;
    quint64 origin_=0,hits_=0,received_=0,lost_=0,throttled_=0;
    std::deque<PointEvent> events_;
};
} // namespace monitor
