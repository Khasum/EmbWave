#include "batch_analysis.h"

#include <cstdio>
#include <limits>

using namespace monitor;

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr,"batch analysis assertion at %d: %s\n",__LINE__,#x); return 1; } } while (false)

int main() {
    const auto stats=batchNumericStats({10,20,30,40,100});
    CHECK(stats.count==5 && stats.minNs==10 && stats.maxNs==100);
    CHECK(stats.p50Ns==30 && stats.p95Ns==100 && stats.p99Ns==100);
    CHECK(qAbs(stats.meanNs-40.0)<0.0001);

    const QStringList tags{"ingress","decode","egress"};
    QList<FrameRow> rows;
    FrameRow first; first.id=1; first.key="100";
    first.hits={{{1,1000}},{{2,1100}},{{3,1300}}}; rows.append(first);
    FrameRow second; second.id=2; second.key="101";
    second.hits={{{4,2000}},{{5,2200}},{{6,2500}}}; rows.append(second);
    FrameRow missing; missing.id=3; missing.key="102";
    missing.hits={{{7,3000}},QList<FrameHit>{},{{8,3500}}}; rows.append(missing);
    FrameRow ambiguous; ambiguous.id=4; ambiguous.key="103";
    ambiguous.hits={{{9,4000}, {10,4001}},{{11,4100}},{{12,4300}}}; rows.append(ambiguous);
    FrameRow reversed; reversed.id=5; reversed.key="104";
    reversed.hits={{{13,5000}},{{14,4900}},{{15,5200}}}; rows.append(reversed);
    const auto result=analyzeFrameRows(rows,tags);
    CHECK(result.stats.totalFrames==5 && result.stats.selectedFrames==5);
    CHECK(result.stats.usableFrames==4);
    CHECK(result.stats.missingFrames==1 && result.stats.ambiguousFrames==1 && result.stats.reversedFrames==1);
    CHECK(result.frames.at(0).endToEndNs==300);
    CHECK(!result.frames.at(2).stageDurations.at(2));
    CHECK(batchFrameAnomalyText(result.frames.at(2)).contains(QStringLiteral("缺测")));

    BatchAnalysisFilter onlyBad;
    onlyBad.onlyAnomalies=true;
    const auto bad=analyzeFrameRows(rows,tags,onlyBad);
    CHECK(bad.stats.selectedFrames==3);
    BatchAnalysisFilter narrow;
    narrow.minDurationNs=400;
    const auto longRows=analyzeFrameRows(rows,tags,narrow);
    CHECK(longRows.stats.selectedFrames==2 && longRows.frames.first().frame.id==2 && longRows.frames.at(1).frame.id==3);
    BatchAnalysisFilter key;
    key.keyContains=QStringLiteral("10");
    CHECK(analyzeFrameRows(rows,tags,key).stats.selectedFrames==5);
    key.keyContains=QStringLiteral("103");
    CHECK(analyzeFrameRows(rows,tags,key).stats.selectedFrames==1);

    const auto stage=analyzeFrameRows(rows,tags).stats.stages;
    CHECK(stage.size()==3 && stage.at(1).duration.count==2);
    return 0;
}



