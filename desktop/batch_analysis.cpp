#include "batch_analysis.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace monitor {
namespace {

quint64 nearestRank(const QList<quint64> &values,double p) {
    if (values.isEmpty()) return 0;
    p=std::clamp(p,0.0,1.0);
    const int rank=std::clamp(int(std::ceil(p*double(values.size()))),1,int(values.size()));
    return values.at(rank-1);
}

QList<quint64> usableDurations(const QList<BatchFrameRecord> &records) {
    QList<quint64> values;
    for (const auto &record:records)
        if (record.endToEndNs) values.append(*record.endToEndNs);
    std::sort(values.begin(),values.end());
    return values;
}

bool acceptedByFilter(const BatchFrameRecord &record,const BatchAnalysisFilter &filter) {
    if (!filter.keyContains.isEmpty() && !record.frame.key.contains(filter.keyContains,Qt::CaseInsensitive))
        return false;
    if (!filter.includeMissing && record.missing) return false;
    if (!filter.includeAmbiguous && record.ambiguous) return false;
    if (!filter.includeReversed && record.reversed) return false;
    if (!filter.includeOutliers && record.outlier) return false;
    if (filter.onlyAnomalies && !record.anomaly) return false;
    if (filter.minDurationNs && (!record.endToEndNs || *record.endToEndNs<*filter.minDurationNs))
        return false;
    if (filter.maxDurationNs && (!record.endToEndNs || *record.endToEndNs>*filter.maxDurationNs))
        return false;
    return true;
}

BatchNumericStats numericStats(QList<quint64> values) {
    BatchNumericStats result;
    if (values.isEmpty()) return result;
    std::sort(values.begin(),values.end());
    result.count=values.size();
    result.minNs=values.front();
    result.maxNs=values.back();
    long double sum=0;
    for (const auto value:values) sum+=value;
    result.meanNs=double(sum/values.size());
    result.p50Ns=nearestRank(values,0.50);
    result.p95Ns=nearestRank(values,0.95);
    result.p99Ns=nearestRank(values,0.99);
    return result;
}

} // namespace

BatchNumericStats batchNumericStats(QList<quint64> values) {
    return numericStats(std::move(values));
}

BatchAnalysisResult analyzeFrameBatch(const QStringList &tags,
                                      const QList<FrameRow> &rows,
                                      int zeroLane,
                                      const BatchAnalysisFilter &filter) {
    BatchAnalysisResult result;
    result.stats.totalFrames=rows.size();
    const int laneCount=tags.size();
    const int lastLane=laneCount-1;
    const bool usableZero=zeroLane>=0 && zeroLane<laneCount;
    QList<BatchFrameRecord> records;
    records.reserve(rows.size());
    for (const auto &row:rows) {
        BatchFrameRecord record;
        record.frame=row;
        record.missing=row.missing();
        record.ambiguous=row.ambiguous();
        record.reversed=row.reversed();
        record.anomaly=record.missing || record.ambiguous || record.reversed;
        record.stageDurations.reserve(std::max(0,laneCount));
        for (int lane=0;lane<laneCount;++lane) {
            if (lane==0) record.stageDurations.append(std::nullopt);
            else record.stageDurations.append(row.duration(lane-1,lane));
        }
        if (usableZero && lastLane>=zeroLane)
            record.endToEndNs=row.duration(zeroLane,lastLane);
        records.append(record);
    }

    const auto allDurations=usableDurations(records);
    if (filter.outlierIqrMultiplier>0 && allDurations.size()>=4) {
        const quint64 q1=nearestRank(allDurations,0.25);
        const quint64 q3=nearestRank(allDurations,0.75);
        const long double spread=static_cast<long double>(q3)-static_cast<long double>(q1);
        const long double low=static_cast<long double>(q1)-filter.outlierIqrMultiplier*spread;
        const long double high=static_cast<long double>(q3)+filter.outlierIqrMultiplier*spread;
        for (auto &record:records) if (record.endToEndNs) {
            const auto value=static_cast<long double>(*record.endToEndNs);
            record.outlier=value<low || value>high;
            record.anomaly=record.anomaly || record.outlier;
        }
    }

    QList<quint64> selectedDurations;
    QList<QList<quint64>> selectedStages(laneCount);
    for (auto &record:records) {
        record.selected=acceptedByFilter(record,filter);
        if (!record.selected) continue;
        result.frames.append(record);
        ++result.stats.selectedFrames;
        if (record.missing) ++result.stats.missingFrames;
        if (record.ambiguous) ++result.stats.ambiguousFrames;
        if (record.reversed) ++result.stats.reversedFrames;
        if (record.outlier) ++result.stats.outlierFrames;
        if (record.endToEndNs) {
            ++result.stats.usableFrames;
            selectedDurations.append(*record.endToEndNs);
        }
        for (int lane=0;lane<selectedStages.size();++lane)
            if (lane<record.stageDurations.size() && record.stageDurations.at(lane))
                selectedStages[lane].append(*record.stageDurations.at(lane));
    }
    result.stats.endToEnd=numericStats(std::move(selectedDurations));
    result.stats.stages.reserve(laneCount);
    for (int lane=0;lane<laneCount;++lane) {
        BatchStageStats stage;
        stage.tag=tags.value(lane);
        stage.duration=numericStats(std::move(selectedStages[lane]));
        result.stats.stages.append(stage);
    }
    return result;
}

QString batchFrameAnomalyText(const BatchFrameRecord &record) {
    QStringList issues;
    if (record.missing) issues.append(QStringLiteral("缺测"));
    if (record.ambiguous) issues.append(QStringLiteral("多重命中"));
    if (record.reversed) issues.append(QStringLiteral("时间倒序"));
    if (record.outlier) issues.append(QStringLiteral("时延离群"));
    return issues.isEmpty()?QStringLiteral("正常"):issues.join(QStringLiteral("、"));
}

} // namespace monitor

namespace monitor {
BatchAnalysisResult analyzeFrameRows(const QList<FrameRow> &rows,
                                     const QStringList &tags,
                                     const BatchAnalysisFilter &filter,
                                     int zeroLane) {
    return analyzeFrameBatch(tags,rows,zeroLane,filter);
}
} // namespace monitor

