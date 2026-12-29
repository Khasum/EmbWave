#include "conditional_point.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <cstdio>

using namespace monitor;

#define CHECK(x) do { \
    if (!(x)) { std::fprintf(stderr,"conditional point assertion at %d: %s\n",__LINE__,#x); return 1; } \
} while (false)

static QByteArray events(const char *tag,const QList<QJsonArray> &rows) {
    QJsonArray array;
    for (const auto &row:rows) array.append(row);
    return QJsonDocument(QJsonObject{{"type","events"},{"tag",tag},{"events",array}})
        .toJson(QJsonDocument::Compact);
}

int main() {
    ConditionalPointRule rule;
    rule.tag="C";
    rule.fieldIndex=0;
    rule.capture.comparator=CaptureComparator::CrossAbove;
    rule.capture.threshold=10;
    rule.capture.preWindowNs=100;
    rule.capture.postWindowNs=50;
    QList<CaptureSegment> segments;
    ConditionalPointAdapter adapter;
    QString error;
    CHECK(adapter.configure(rule,[&](const CaptureSegment &segment){segments.append(segment);},&error));
    CHECK(adapter.arm());
    CHECK(adapter.ingest(events("A",{QJsonArray{"900",1,QJsonArray{"1"}}}),&error));
    CHECK(adapter.ignoredFrames()==1 && adapter.acceptedEvents()==0);
    CHECK(adapter.ingest(events("C",{
        QJsonArray{"1000",1,QJsonArray{"1"}},
        QJsonArray{"1050",1,QJsonArray{"2"}},
        QJsonArray{"1100",1,QJsonArray{"20"}},
        QJsonArray{"1150",1,QJsonArray{"21"}}
    }),&error));
    CHECK(adapter.acceptedEvents()==4 && segments.size()==1);
    CHECK(segments.front().triggerNs==1100 && segments.front().preWindowComplete &&
          segments.front().postWindowComplete && segments.front().samples.size()==4);
    const auto encoded=encodeConditionalSegment(rule,segments.front());
    ConditionalPointRule decodedRule;
    CaptureSegment decodedSegment;
    CHECK(decodeConditionalSegment(encoded,decodedRule,decodedSegment,error));
    CHECK(decodedRule.tag=="C" && decodedRule.fieldIndex==0 &&
          decodedRule.capture.historyCapacity==4096 &&
          decodedRule.capture.segmentCapacity==65536 &&
          decodedSegment.triggerNs==1100 && decodedSegment.samples.size()==4);

    // The Linux collector emits the same self-describing frame directly.
    const QByteArray deviceSegment=R"json({"type":"condition-segment","version":1,"tag":"C","fieldIndex":0,"comparator":3,"threshold":"10.000000","preWindowNs":"100","postWindowNs":"50","repeat":false,"cooldownNs":"0","historyCapacity":65536,"triggerNs":"1100","firstNs":"1000","lastNs":"1150","preWindowComplete":true,"postWindowComplete":true,"interrupted":false,"missingConditions":"0","reason":"后窗完成","samples":[{"ns":"1000","value":"1.000000","payload":"WzEwMDAsMSxbIjEiXV0="},{"ns":"1050","value":"2.000000"},{"ns":"1100","value":"20.000000"},{"ns":"1150","value":"21.000000"}]})json";
    CHECK(decodeConditionalSegment(deviceSegment,decodedRule,decodedSegment,error));
    CHECK(decodedRule.capture.historyCapacity==65536 && decodedSegment.triggerNs==1100 && decodedSegment.samples.front().payload==
          QByteArray("[1000,1,[\"1\"]]"));

    // Null or malformed numeric values are unknown and do not trigger.
    adapter.reset();
    CHECK(adapter.arm());
    CHECK(adapter.ingest(events("C",{
        QJsonArray{"2000",1,QJsonArray{QJsonValue()}},
        QJsonArray{"2010",1,QJsonArray{"20"}}
    }),&error));
    CHECK(adapter.window().triggerCount()==0 && adapter.window().missingConditions()==1);

    // A malformed matching frame is rejected without silently consuming a
    // partial event batch.
    const auto before=adapter.acceptedEvents();
    CHECK(!adapter.ingest(QJsonDocument(QJsonObject{{"type","events"},{"tag","C"},
        {"events",QJsonArray{QJsonArray{"2020",1,QJsonArray{"20"}},
                             QJsonArray{"2030",1}}}}).toJson(QJsonDocument::Compact),&error));
    CHECK(adapter.invalidFrames()==1 && adapter.acceptedEvents()==before && error.contains("字段数量"));

    // Timestamp-order errors are rejected before any row in the batch is
    // consumed, preserving the prior valid capture state.
    const auto acceptedBeforeOrder=adapter.acceptedEvents();
    CHECK(!adapter.ingest(events("C",{
        QJsonArray{"2040",1,QJsonArray{"20"}},
        QJsonArray{"2030",1,QJsonArray{"20"}}
    }),&error));
    CHECK(adapter.invalidFrames()==2 && adapter.acceptedEvents()==acceptedBeforeOrder &&
          error.contains("时间倒退"));

    // An active window is emitted with an explicit interruption reason.
    adapter.reset();
    CHECK(adapter.arm());
    CHECK(adapter.ingest(events("C",{
        QJsonArray{"3000",1,QJsonArray{"1"}},
        QJsonArray{"3010",1,QJsonArray{"20"}}
    }),&error));
    auto aborted=adapter.abort("设备断开");
    CHECK(aborted.has_value() && aborted->interrupted && aborted->reason=="设备断开");
    CHECK(segments.size()==2);
    return 0;
}
