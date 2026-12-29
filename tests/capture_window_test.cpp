#include "capture_window.h"

#include <cmath>
#include <cstdio>
#include <limits>

using namespace monitor;

#define CHECK(x) do { \
    if (!(x)) { std::fprintf(stderr,"capture_window assertion at %d: %s\n",__LINE__,#x); return 1; } \
} while (false)

static CaptureSample sample(quint64 ns,double value,const char *payload="") {
    return {ns,value,QByteArray(payload)};
}

int main() {
    // A complete rising-edge capture keeps the requested pre-window and
    // closes only after a record reaches the post-window deadline.
    CaptureWindow window;
    CaptureRule rule;
    rule.comparator=CaptureComparator::CrossAbove;
    rule.threshold=10;
    rule.preWindowNs=100;
    rule.postWindowNs=50;
    rule.historyCapacity=16;
    CHECK(window.configure(rule));
    CHECK(window.arm() && window.state()==CaptureState::Warming);
    CHECK(!window.push(sample(1000,1)).has_value());
    CHECK(!window.push(sample(1050,2)).has_value());
    CHECK(window.state()==CaptureState::Warming);
    CHECK(!window.push(sample(1100,20)).has_value());
    CHECK(window.state()==CaptureState::PostTrigger && window.triggerCount()==1);
    CHECK(!window.push(sample(1125,21)).has_value());
    auto complete=window.push(sample(1150,22));
    CHECK(complete.has_value());
    CHECK(complete->triggerNs==1100 && complete->firstNs==1000 && complete->lastNs==1150);
    CHECK(complete->samples.size()==5 && complete->preWindowComplete &&
          complete->postWindowComplete && !complete->interrupted);
    CHECK(window.state()==CaptureState::Completed && window.completed()==1);

    // A short pre-history is explicit and never padded with synthetic zeroes.
    CaptureRule shortRule=rule;
    shortRule.preWindowNs=100;
    shortRule.postWindowNs=0;
    CaptureWindow shortWindow(shortRule);
    CHECK(shortWindow.arm());
    CHECK(!shortWindow.push(sample(2000,1)).has_value());
    auto shortSegment=shortWindow.push(sample(2050,20));
    CHECK(shortSegment.has_value());
    CHECK(!shortSegment->preWindowComplete && shortSegment->firstNs==2000 &&
          shortSegment->lastNs==2050 && shortSegment->postWindowComplete);

    // Repeated captures honor cooldown, count conflicts during the post-window,
    // and re-arm after the condition falls below the threshold.
    CaptureRule repeatRule;
    repeatRule.comparator=CaptureComparator::Above;
    repeatRule.threshold=10;
    repeatRule.postWindowNs=20;
    repeatRule.repeat=true;
    repeatRule.cooldownNs=100;
    CaptureWindow repeat(repeatRule);
    CHECK(repeat.configure(repeatRule) && repeat.arm());
    CHECK(!repeat.push(sample(3000,0)).has_value());
    CHECK(!repeat.push(sample(3010,20)).has_value());
    CHECK(!repeat.push(sample(3015,21)).has_value());
    CHECK(repeat.conflicts()==1);
    auto first=repeat.push(sample(3030,20));
    CHECK(first.has_value() && repeat.state()==CaptureState::Waiting);
    // This is a level hit inside the cooldown and must not start a segment.
    CHECK(!repeat.push(sample(3050,20)).has_value());
    CHECK(repeat.ignoredCooldown()==1 && repeat.triggerCount()==1);
    CHECK(!repeat.push(sample(3060,0)).has_value());
    CHECK(!repeat.push(sample(3120,20)).has_value());
    CHECK(repeat.triggerCount()==2 && repeat.state()==CaptureState::PostTrigger);

    // An interrupted post-window preserves the partial data and reason.
    CaptureRule interruptRule;
    interruptRule.comparator=CaptureComparator::CrossAbove;
    interruptRule.threshold=1;
    interruptRule.postWindowNs=100;
    CaptureWindow interrupted(interruptRule);
    CHECK(interrupted.configure(interruptRule) && interrupted.arm());
    CHECK(!interrupted.push(sample(4000,0)).has_value());
    CHECK(!interrupted.push(sample(4010,2)).has_value());
    auto aborted=interrupted.abort("设备退出");
    CHECK(aborted.has_value() && aborted->interrupted && !aborted->postWindowComplete);
    CHECK(aborted->reason=="设备退出" && interrupted.state()==CaptureState::Aborted);

    // Missing values are unknown and never satisfy a crossing condition.
    CaptureWindow missing(interruptRule);
    CHECK(missing.arm());
    CHECK(!missing.push(sample(5000,std::numeric_limits<double>::quiet_NaN())).has_value());
    CHECK(!missing.push(sample(5010,2)).has_value());
    CHECK(missing.triggerCount()==0 && missing.missingConditions()==1);

    // Non-monotonic device time aborts an active capture rather than silently
    // reordering samples.
    CaptureWindow order(interruptRule);
    CHECK(order.arm());
    CHECK(!order.push(sample(6000,0)).has_value());
    CHECK(!order.push(sample(6010,2)).has_value());
    auto orderAbort=order.push(sample(6005,3));
    CHECK(orderAbort.has_value() && orderAbort->interrupted);
    CHECK(order.state()==CaptureState::Aborted && order.lastError().contains("倒退"));

    // A long post-window is bounded independently from the pre-trigger ring.
    CaptureRule boundedRule;
    boundedRule.comparator=CaptureComparator::Above;
    boundedRule.threshold=1;
    boundedRule.postWindowNs=100;
    boundedRule.historyCapacity=8;
    boundedRule.segmentCapacity=2;
    CaptureWindow boundedWindow(boundedRule);
    CHECK(boundedWindow.arm());
    CHECK(!boundedWindow.push(sample(7000,2)).has_value());
    CHECK(boundedWindow.state()==CaptureState::PostTrigger);
    CHECK(!boundedWindow.push(sample(7010,2)).has_value());
    const auto bounded=boundedWindow.push(sample(7020,2));
    CHECK(bounded && bounded->interrupted &&
          bounded->reason=="条件段样本超过上限");
    return 0;
}
