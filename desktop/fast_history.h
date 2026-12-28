#pragma once
#include "watch_chart.h"
#include <QJsonObject>
#include <array>
#include <deque>
#include <memory>

namespace monitor {
struct FastVariable {
    QString name, type;
    char kind;
    int size;
    double number(quint64 raw) const;
    QString text(quint64 raw) const;
};

struct FastRecord {
    quint64 seq, ns;
    quint32 span, missed;
    std::array<quint64,8> raw{};
};

struct FastRangeStat {
    QString name;
    QString minimum;
    QString maximum;
    QString average;
    QString p95;
    QString p99;
    quint64 samples=0;
    quint64 gaps=0;
};

// Complete blocks are immutable. A paused view shares them with the live
// writer, which only copies the tail block before the next append.
class FastHistory {
public:
    bool catalog(const QJsonObject &obj);
    bool configure(quint32 rev, int periodUs, const QList<int> &ids, int count);
    bool ingest(QByteArrayView bytes);
    QList<WatchTrace> traces(qint64 endUs,int windowMs,int pixels) const;
    QStringList readings(qint64 wantedUs,qint64 *snapped=nullptr) const;
    QList<FastRangeStat> rangeStats(qint64 firstUs,qint64 lastUs) const;
    const QList<FastVariable> &variables() const {return vars_;}
    const QList<int> &selected() const {return ids_;}
    qint64 lastUs() const {return lastNs_/1000;}
    quint64 lastDeviceNs() const {return lastNs_;}
    qint64 firstUs() const;
    quint64 samples() const {return samples_;}
    quint64 missed() const {return missed_;}
    quint32 spanPeakNs() const {return peak_;}
    struct Timing {
        int groups=0;
        quint64 spanP99=0, jitterP99=0;
    };
    Timing recentTiming() const;
    bool complete() const {return complete_;}
    double rate() const;
    int period() const {return period_;}
    static QColor color(int i);
private:
    struct Block {
        quint32 version;
        QList<int> ids;
        QVector<FastRecord> rows;
    };
    std::deque<std::shared_ptr<Block>> blocks_;
    qsizetype firstRow_=0; // First retained row in the front block, local to each frozen view.
    QList<FastVariable> vars_;
    QList<int> ids_;
    quint32 rev_=0,peak_=0;
    int period_=0,limit_=0;
    quint64 samples_=0,lastNs_=0,startNs_=0,missed_=0;
    bool complete_=false;
};
} // namespace monitor
