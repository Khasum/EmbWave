#pragma once

#include "frame_history.h"

#include <QList>
#include <QString>
#include <QStringList>
#include <optional>

namespace monitor {

// A compact description of a batch's timing distribution. Percentiles use the
// nearest-rank definition so the values are deterministic for short captures.
struct BatchNumericStats {
    int count=0;
    quint64 minNs=0;
    quint64 maxNs=0;
    double meanNs=0.0;
    quint64 p50Ns=0;
    quint64 p95Ns=0;
    quint64 p99Ns=0;
    bool valid() const {return count>0;}
};

struct BatchStageStats {
    QString tag;
    BatchNumericStats duration;
};

struct BatchAnalysisFilter {
    // Empty key filter accepts every business key.
    QString keyContains;
    bool onlyAnomalies=false;
    bool includeMissing=true;
    bool includeAmbiguous=true;
    bool includeReversed=true;
    bool includeOutliers=true;
    std::optional<quint64> minDurationNs;
    std::optional<quint64> maxDurationNs;
    // Tukey upper/lower fences are enabled only when this is positive and at
    // least four usable durations are available.
    double outlierIqrMultiplier=1.5;
};

struct BatchFrameRecord {
    FrameRow frame;
    std::optional<quint64> endToEndNs;
    QList<std::optional<quint64>> stageDurations;
    bool missing=false;
    bool ambiguous=false;
    bool reversed=false;
    bool outlier=false;
    bool anomaly=false;
    bool selected=false;
};

struct BatchAnalysisStats {
    int totalFrames=0;
    int selectedFrames=0;
    int usableFrames=0;
    int missingFrames=0;
    int ambiguousFrames=0;
    int reversedFrames=0;
    int outlierFrames=0;
    BatchNumericStats endToEnd;
    QList<BatchStageStats> stages;
};

struct BatchAnalysisResult {
    QList<BatchFrameRecord> frames;
    BatchAnalysisStats stats;
};

BatchNumericStats batchNumericStats(QList<quint64> values);
BatchAnalysisResult analyzeFrameBatch(const QStringList &tags,
                                      const QList<FrameRow> &rows,
                                      int zeroLane=0,
                                      const BatchAnalysisFilter &filter={});
QString batchFrameAnomalyText(const BatchFrameRecord &record);

// Convenience order used by replay and batch-analysis views.
BatchAnalysisResult analyzeFrameRows(const QList<FrameRow> &rows,
                                     const QStringList &tags,
                                     const BatchAnalysisFilter &filter={},
                                     int zeroLane=0);

} // namespace monitor

