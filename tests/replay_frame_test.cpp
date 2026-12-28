#include "recording.h"
#include "replay_decoder.h"
#include "replay_source.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <cstdio>

using namespace monitor;

#define CHECK(x) do { \
    if (!(x)) { std::fprintf(stderr,"replay frame assertion at %d: %s\n",__LINE__,#x); return 1; } \
} while (false)

static QByteArray json(const QJsonObject &object) {
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

static QJsonObject locals(quint64 offset) {
    return QJsonObject{{"type","locals"},{"buildId","build1"},
                       {"offset",QString::number(offset)},
                       {"fields",QJsonArray{
                           QJsonObject{{"id",0},{"name","frame_id"},{"type","uint64"},
                                        {"location","stack+0"},{"reason",""},
                                        {"kind","u"},{"bytes",8}}}},
                       {"note",""}};
}

static QJsonObject events(const QString &tag,quint64 ns,const QString &key) {
    return QJsonObject{{"type","events"},{"tag",tag},{"hits","1"},
                       {"lost","0"},{"throttle","0"},{"events",QJsonArray{
                           QJsonArray{QString::number(ns),1,QJsonArray{key}}}}};
}

int main() {
    QTemporaryDir dir;
    CHECK(dir.isValid());
    const auto path=dir.filePath("frame.ewr");
    QString error;
    RecordingWriter writer;
    CHECK(writer.open(path,QJsonObject{{"arch","x86_64"}},error));
    const QJsonObject pointConfig{{"type","point-config"},{"buildId","build1"},
        {"command","GROUP build1 A:1:123:16:1:0 B:2:124:20:1:0"},
        {"sites",QJsonArray{
            QJsonObject{{"tag","A"},{"path","/src/rx.cpp"},{"line",42},{"instruction","ldr x0, [sp]"}},
            QJsonObject{{"tag","B"},{"path","/src/alg.cpp"},{"line",88},{"instruction","bl step"}}}}};
    const QJsonObject frameConfig{{"type","frame-config"},{"version",1},
        {"buildId","build1"},{"lanes",QJsonArray{
            QJsonObject{{"tag","A"},{"keyId",0},{"qualifierId",-1}},
            QJsonObject{{"tag","B"},{"keyId",0},{"qualifierId",-1}}}}};
    CHECK(writer.append(RecordingKind::Config,1,0,json(pointConfig),error));
    CHECK(writer.append(RecordingKind::PointJson,2,0,json(locals(16)),error));
    CHECK(writer.append(RecordingKind::PointJson,3,0,json(locals(20)),error));
    CHECK(writer.append(RecordingKind::Config,4,0,json(frameConfig),error));
    CHECK(writer.append(RecordingKind::PointJson,5,100,json(events("A",100,"42")),error));
    CHECK(writer.append(RecordingKind::PointJson,6,110,json(events("B",110,"42")),error));
    CHECK(writer.close(error));

    ReplaySource source;
    CHECK(source.open(path,error));
    ReplayDecoder decoder;
    const auto stats=decoder.decode(source);
    CHECK(stats.invalid==0 && stats.pointFrames==4 && stats.pointEvents==2);
    CHECK(decoder.frameTags()==QStringList({"A","B"}));
    CHECK(decoder.pointSites().value("A").contains("/src/rx.cpp:42"));
    const auto rows=decoder.frames().window();
    CHECK(rows.size()==1 && rows.front().complete());
    CHECK(rows.front().key=="42" && rows.front().duration(0,1).value_or(0)==10);
    CHECK(decoder.frameStatus().contains("已重建"));

    // A legacy recording without an explicit plan must stay safe and empty.
    const auto legacy=dir.filePath("legacy.ewr");
    RecordingWriter old;
    CHECK(old.open(legacy,QJsonObject{{"arch","x86_64"}},error));
    CHECK(old.append(RecordingKind::PointJson,1,100,json(events("A",100,"42")),error));
    CHECK(old.close(error));
    ReplaySource oldSource;
    CHECK(oldSource.open(legacy,error));
    ReplayDecoder oldDecoder;
    oldDecoder.decode(oldSource);
    CHECK(oldDecoder.frames().window().isEmpty() && oldDecoder.frameStatus().contains("没有帧关联配置"));
    return 0;
}
