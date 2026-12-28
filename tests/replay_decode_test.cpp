#include "recording.h"
#include "conditional_point.h"
#include "replay_decoder.h"
#include "replay_source.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QtEndian>
#include <cstdio>

using namespace monitor;

#define CHECK(x) do { \
    if (!(x)) { std::fprintf(stderr,"replay decode assertion at %d: %s\n",__LINE__,#x); return 1; } \
} while (false)

static QByteArray fastBlock() {
    QByteArray bytes(56,Qt::Uninitialized);
    bytes.replace(0,4,"EWF1");
    auto put32=[&](int offset,quint32 value) {
        qToLittleEndian<quint32>(value,reinterpret_cast<uchar *>(bytes.data()+offset));
    };
    auto put64=[&](int offset,quint64 value) {
        qToLittleEndian<quint64>(value,reinterpret_cast<uchar *>(bytes.data()+offset));
    };
    put32(4,1);put32(8,1000);put32(12,1);put32(16,1);put32(20,0);
    put64(24,1);put64(32,100);put32(40,0);put32(44,0);put64(48,42);
    return bytes;
}

int main() {
    QTemporaryDir dir;
    CHECK(dir.isValid());
    const auto path=dir.filePath("decode.ewr");
    QString error;
    RecordingWriter writer;
    CHECK(writer.open(path,QJsonObject{{"arch","x86_64"}},error));
    const QJsonObject catalog{{"type","catalog"},{"fast",1},{"variables",QJsonArray{
        QJsonObject{{"name","x"},{"type","uint32"},{"kind","u"},{"size",4}}}}};
    const QJsonObject config{{"type","fast-config"},{"revision",1},{"periodUs",1000},
                             {"count",0},{"ids",QJsonArray{0}}};
    const QJsonObject pointConfig{{"type","point-config"},{"buildId","build1"},
                                  {"command","GROUP build1 A:1:123:16:2:-"}};
    const QJsonObject locals{{"type","locals"},{"buildId","build1"},{"offset","16"},
                             {"fields",QJsonArray{}},{"note",""}};
    const QJsonObject pointEvents{{"type","events"},{"tag","A"},{"hits","2"},
                                  {"lost","0"},{"throttle","0"},{"events",QJsonArray{
                                       QJsonArray{"100",3},QJsonArray{"200",4}}}};
    const QJsonObject unknownPoint{{"type","events"},{"tag","B"},{"hits","1"},
                                   {"lost","0"},{"throttle","0"},{"events",QJsonArray{
                                       QJsonArray{"300",3}}}};
    CHECK(writer.append(RecordingKind::Config,1,0,QJsonDocument(catalog).toJson(QJsonDocument::Compact),error));
    CHECK(writer.append(RecordingKind::Config,2,0,QJsonDocument(config).toJson(QJsonDocument::Compact),error));
    CHECK(writer.append(RecordingKind::Config,3,0,QJsonDocument(pointConfig).toJson(QJsonDocument::Compact),error));
    CHECK(writer.append(RecordingKind::FastEwf,4,100,fastBlock(),error));
    CHECK(writer.append(RecordingKind::PointJson,5,0,QJsonDocument(locals).toJson(QJsonDocument::Compact),error));
    CHECK(writer.append(RecordingKind::PointJson,6,200,QJsonDocument(pointEvents).toJson(QJsonDocument::Compact),error));
    CHECK(writer.append(RecordingKind::PointJson,7,300,QJsonDocument(unknownPoint).toJson(QJsonDocument::Compact),error));
    CHECK(writer.append(RecordingKind::Gap,8,0,"{\"dropped\":\"1\"}",error));
    ConditionalPointRule conditionRule;
    conditionRule.tag="A";
    conditionRule.fieldIndex=0;
    conditionRule.capture.comparator=CaptureComparator::CrossAbove;
    conditionRule.capture.threshold=10;
    CaptureSegment conditionSegment;
    conditionSegment.triggerNs=200;
    conditionSegment.firstNs=200;
    conditionSegment.lastNs=200;
    conditionSegment.preWindowComplete=false;
    conditionSegment.postWindowComplete=false;
    conditionSegment.reason="测试条件段";
    conditionSegment.samples={{200,20,{}}};
    CHECK(writer.append(RecordingKind::ConditionJson,9,200,
                        encodeConditionalSegment(conditionRule,conditionSegment),error));
    CHECK(writer.close(error));

    ReplaySource source;
    CHECK(source.open(path,error));
    ReplayDecoder decoder;
    const auto stats=decoder.decode(source);
    CHECK(stats.configs==3 && stats.fastBlocks==1 && stats.pointFrames==2 && stats.pointEvents==2 &&
          stats.gaps==1 && stats.conditionSegments==1);
    CHECK(stats.invalid==1 && decoder.fast().samples()==1 && !stats.errors.isEmpty());
    CHECK(decoder.statusAt(3).contains("有效") && decoder.statusAt(5).contains("通过"));
    CHECK(decoder.stateAt(3).fastSamples==1 && decoder.stateAt(5).pointSamples==2 &&
          decoder.stateAt(6).invalid==1 && decoder.stateAt(7).gaps==1);
    return 0;
}
