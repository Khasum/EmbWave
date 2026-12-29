#include "condition_capture.h"

#include <cmath>
#include <cstdio>
#include <string>

using namespace embwave::point;

#define CHECK(x) do { \
    if (!(x)) { std::fprintf(stderr,"condition capture assertion at %d: %s\n",__LINE__,#x); return 1; } \
} while (false)

static ConditionSample sample(uint64_t ns,double value) {
    return {ns,value,"[\""+std::to_string(ns)+"\",0,[\""+std::to_string(value)+"\"]]"};
}

int main() {
    ConditionRule rule;
    rule.tag="A";
    rule.comparator=ConditionComparator::CrossAbove;
    rule.threshold=10;
    rule.preWindowNs=100;
    rule.postWindowNs=100;
    rule.historyCapacity=8;
    rule.historyBytes=4096;
    rule.segmentCapacity=16;
    ConditionCapture capture;
    std::string error;
    CHECK(capture.configure(rule) && capture.arm(&error));
    CHECK(!capture.push(sample(1000,1),&error));
    CHECK(!capture.push(sample(1050,2),&error));
    CHECK(!capture.push(sample(1100,20),&error));
    CHECK(capture.state()==ConditionState::PostTrigger);
    CHECK(!capture.push(sample(1150,21),&error));
    const auto segment=capture.push(sample(1200,22),&error);
    CHECK(segment && segment->postWindowComplete && !segment->interrupted);
    CHECK(segment->triggerNs==1100 && segment->firstNs==1000 && segment->lastNs==1200);
    CHECK(segment->preWindowComplete && segment->samples.size()==5);
    const auto encoded=encodeConditionSegment(*segment);
    CHECK(encoded.find("\"type\":\"condition-segment\"")!=std::string::npos);
    CHECK(encoded.find("\"conflicts\":\"0\"")!=std::string::npos);
    CHECK(encoded.find("\"segmentCapacity\":16")!=std::string::npos);

    rule.repeat=true;
    rule.comparator=ConditionComparator::Above;
    rule.cooldownNs=300;
    rule.preWindowNs=0;
    rule.postWindowNs=0;
    CHECK(capture.configure(rule) && capture.arm(&error));
    CHECK(capture.push(sample(2000,1),&error)==std::nullopt);
    CHECK(capture.push(sample(2050,20),&error).has_value());
    CHECK(capture.push(sample(2100,30),&error)==std::nullopt);
    CHECK(capture.ignoredCooldown()==1);
    CHECK(capture.push(sample(2400,30),&error).has_value());

    // Segment conflict counts are local to each repeated capture while the
    // aggregate counter remains available for diagnostics.
    ConditionRule segmentedRule=rule;
    segmentedRule.postWindowNs=20;
    segmentedRule.cooldownNs=0;
    ConditionCapture segmented;
    CHECK(segmented.configure(segmentedRule) && segmented.arm(&error));
    CHECK(!segmented.push(sample(6000,0),&error));
    CHECK(!segmented.push(sample(6010,20),&error));
    CHECK(!segmented.push(sample(6015,21),&error));
    const auto firstSegment=segmented.push(sample(6030,21),&error);
    CHECK(firstSegment && firstSegment->conflicts==1);
    CHECK(!segmented.push(sample(6040,0),&error));
    CHECK(!segmented.push(sample(6050,20),&error));
    CHECK(!segmented.push(sample(6055,21),&error));
    const auto secondSegment=segmented.push(sample(6070,21),&error);
    CHECK(secondSegment && secondSegment->conflicts==1 && segmented.conflicts()==2);

    rule.repeat=false;
    rule.comparator=ConditionComparator::Above;
    rule.threshold=1;
    rule.preWindowNs=100;
    rule.postWindowNs=100;
    CHECK(capture.configure(rule) && capture.arm(&error));
    CHECK(!capture.push(ConditionSample{3000,std::nullopt,"null"},&error));
    CHECK(!capture.push(sample(3050,2),&error));
    CHECK(capture.state()==ConditionState::PostTrigger);
    const auto partial=capture.abort("设备退出");
    CHECK(partial && partial->interrupted && !partial->postWindowComplete);
    CHECK(partial->missingConditions>=1);

    rule.preWindowNs=0;
    rule.postWindowNs=100;
    CHECK(capture.configure(rule) && capture.arm(&error));
    CHECK(!capture.push(sample(3500,0),&error));
    CHECK(!capture.push(sample(3510,2),&error));
    const auto invalidTime=capture.push(ConditionSample{0,3,"invalid-time"},&error);
    CHECK(invalidTime && invalidTime->interrupted &&
          invalidTime->reason=="条件样本时间无效" && error=="条件样本时间无效");

    rule.preWindowNs=0;
    rule.postWindowNs=50;
    CHECK(capture.configure(rule) && capture.arm(&error));
    CHECK(!capture.push(sample(4000,0),&error));
    CHECK(!capture.push(sample(4050,2),&error));
    const auto reversed=capture.push(ConditionSample{4040,3,"backward"},&error);
    CHECK(reversed && reversed->interrupted);
    CHECK(capture.state()==ConditionState::Aborted);
    CHECK(error=="设备时间戳倒退");

    rule.comparator=ConditionComparator::Above;
    rule.postWindowNs=0;
    rule.historyCapacity=2;
    rule.historyBytes=1000;
    CHECK(capture.configure(rule) && capture.arm(&error));
    CHECK(!capture.push(sample(5000,0),&error));
    CHECK(!capture.push(sample(5050,0),&error));
    CHECK(!capture.push(sample(5100,0),&error));
    CHECK(capture.historySize()==2);
    return 0;
}
