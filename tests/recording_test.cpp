#include "recording.h"

#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtEndian>
#include <cstdio>

using namespace monitor;

#define CHECK(x) do { \
    if (!(x)) { std::fprintf(stderr,"recording assertion at %d: %s\n",__LINE__,#x); return 1; } \
} while (false)

static QByteArray readFile(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return file.readAll();
}

static bool writeFile(const QString &path,const QByteArray &bytes) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly|QIODevice::Truncate) &&
           file.write(bytes)==bytes.size();
}

int main() {
    QTemporaryDir dir;
    CHECK(dir.isValid());
    const auto path=dir.filePath("session.ewr");
    QString error;
    RecordingWriter writer;
    CHECK(writer.open(path,QJsonObject{{"arch","x86_64"},{"session","s1"}},error));
    CHECK(writer.append(RecordingKind::Snapshot,1,1000,"snapshot",error));
    CHECK(writer.append(RecordingKind::FastEwf,2,2000,"EWF1-block",error));
    CHECK(writer.append(RecordingKind::PointJson,3,3000,"{\"type\":\"events\"}",error));
    CHECK(writer.records()==3);
    CHECK(writer.close(error));

    RecordingReader reader;
    CHECK(reader.open(path,error));
    CHECK(reader.sealed() && !reader.truncated() && !reader.corrupt());
    CHECK(reader.metadata().value("arch").toString()=="x86_64");
    CHECK(reader.entries().size()==3);
    CHECK(reader.entries().at(1).kind==RecordingKind::FastEwf);
    CHECK(reader.entries().at(2).deviceNs==3000);
    CHECK(reader.entries().at(0).payload=="snapshot");
    CHECK(reader.lowerBoundDeviceNs(0)==0 && reader.lowerBoundDeviceNs(2000)==1 &&
          reader.lowerBoundDeviceNs(4000)==3);

    const auto original=readFile(path);
    const auto truncated=dir.filePath("truncated.ewr");
    CHECK(original.size()>5 && writeFile(truncated,original.left(original.size()-5)));
    RecordingReader tail;
    CHECK(tail.open(truncated,error));
    CHECK(tail.truncated() && !tail.sealed() && tail.entries().size()==3);

    const auto damaged=dir.filePath("damaged.ewr");
    auto damagedBytes=original;
    // Header (20) + compact metadata + first chunk header (28), then payload.
    const auto metadataSize=qFromLittleEndian<quint32>(
        reinterpret_cast<const uchar *>(original.constData()+12));
    const int payloadOffset=20+metadataSize+28;
    CHECK(payloadOffset<damagedBytes.size());
    damagedBytes[payloadOffset]^=char(0x7f);
    CHECK(writeFile(damaged,damagedBytes));
    RecordingReader bad;
    CHECK(bad.open(damaged,error));
    CHECK(bad.corrupt() && bad.entries().isEmpty());

    // An active manual recording keeps its valid prefix visible so a crash or
    // forced stop can still be opened as a truncated EWREC file.
    const auto partial=dir.filePath("partial.ewr");
    RecordingWriter liveWriter;
    CHECK(liveWriter.open(partial,QJsonObject{{"mode","partial"}},error));
    for (quint64 i=1;i<=128;++i)
        CHECK(liveWriter.append(RecordingKind::Marker,i,4000+i,"prefix",error));
    RecordingReader liveReader;
    CHECK(liveReader.open(partial,error) && liveReader.truncated() &&
          liveReader.entries().size()==128 && liveReader.entries().front().payload=="prefix");
    liveWriter.cancel();
    CHECK(!QFileInfo::exists(partial));

    const auto wrong=dir.filePath("wrong-version.ewr");
    auto wrongBytes=original;
    wrongBytes[8]=char(2);
    CHECK(writeFile(wrong,wrongBytes));
    RecordingReader unknown;
    CHECK(!unknown.open(wrong,error));
    CHECK(error.contains("版本"));

    const auto queued=dir.filePath("queued.ewr");
    RecordingQueue queue;
    CHECK(queue.start(queued,QJsonObject{{"mode","async"}},error));
    for (quint64 i=1;i<=6;++i)
        CHECK(queue.enqueue(RecordingKind::Marker,i,i*100,"marker"));
    CHECK(queue.stop(error));
    RecordingReader queuedReader;
    CHECK(queuedReader.open(queued,error) && queuedReader.sealed());
    CHECK(queuedReader.entries().size()==6 && queue.dropped()==0);

    const auto controlled=dir.filePath("controlled.ewr");
    RecordingController controller;
    CHECK(controller.start(controlled,QJsonObject{{"mode","controller"}},error));
    CHECK(controller.active());
    CHECK(controller.push(RecordingKind::Snapshot,"snapshot",1100));
    CHECK(controller.push(RecordingKind::FastEwf,"fast",1200));
    CHECK(controller.push(RecordingKind::PointJson,"point",1300));
    CHECK(controller.stop(error));
    CHECK(!controller.active() && controller.dropped()==0);
    RecordingReader controlledReader;
    CHECK(controlledReader.open(controlled,error) && controlledReader.sealed());
    CHECK(controlledReader.entries().size()==3);
    CHECK(controlledReader.entries().at(0).sequence==1 &&
          controlledReader.entries().at(2).sequence==3);

    RecordingQueue invalid;
    CHECK(!invalid.start(dir.filePath("missing/subdir/out.ewr"),{},error));
    CHECK(error.contains("创建") || error.contains("打开"));
    return 0;
}
