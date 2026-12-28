#include "conditional_recorder.h"
#include "recording.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <cstdio>

using namespace monitor;

#define CHECK(x) do { \
    if (!(x)) { std::fprintf(stderr,"conditional recorder assertion at %d: %s\n",__LINE__,#x); return 1; } \
} while (false)

static QByteArray events(const char *tag,const QList<QJsonArray> &rows) {
    QJsonArray array;
    for (const auto &row:rows) array.append(row);
    return QJsonDocument(QJsonObject{{"type","events"},{"tag",tag},{"events",array}})
        .toJson(QJsonDocument::Compact);
}

int main() {
    QTemporaryDir dir;
    CHECK(dir.isValid());
    const auto path=dir.filePath("conditional.ewr");
    QString error;
    RecordingController sink;
    CHECK(sink.start(path,QJsonObject{{"arch","x86_64"}},error));

    ConditionalPointRule rule;
    rule.tag="C";
    rule.fieldIndex=0;
    rule.capture.comparator=CaptureComparator::CrossAbove;
    rule.capture.threshold=10;
    rule.capture.preWindowNs=100;
    rule.capture.postWindowNs=50;
    ConditionalPointRecorder recorder;
    CHECK(recorder.start(sink,rule,error) && recorder.active());
    CHECK(recorder.ingest(events("C",{
        QJsonArray{"1000",1,QJsonArray{"1"}},
        QJsonArray{"1050",1,QJsonArray{"2"}},
        QJsonArray{"1100",1,QJsonArray{"20"}},
        QJsonArray{"1150",1,QJsonArray{"21"}}
    }),error));
    CHECK(recorder.stop(error) && !recorder.active());
    CHECK(sink.stop(error));

    RecordingReader reader;
    CHECK(reader.open(path,error) && reader.entries().size()==1);
    CHECK(reader.entries().front().kind==RecordingKind::ConditionJson);
    ConditionalPointRule decodedRule;
    CaptureSegment decodedSegment;
    CHECK(decodeConditionalSegment(reader.entries().front().payload,decodedRule,decodedSegment,error));
    CHECK(decodedRule.tag=="C" && decodedSegment.triggerNs==1100 &&
          decodedSegment.postWindowComplete);
    return 0;
}
