#include "replay_source.h"

#include <QTemporaryDir>
#include <cstdio>

using namespace monitor;

#define CHECK(x) do { \
    if (!(x)) { std::fprintf(stderr,"replay assertion at %d: %s\n",__LINE__,#x); return 1; } \
} while (false)

int main() {
    QTemporaryDir dir;
    CHECK(dir.isValid());
    const auto path=dir.filePath("timeline.ewr");
    QString error;
    RecordingWriter writer;
    CHECK(writer.open(path,QJsonObject{{"sessionId","s1"}},error));
    CHECK(writer.append(RecordingKind::Config,1,0,"config",error));
    CHECK(writer.append(RecordingKind::FastEwf,2,300,"fast-300",error));
    CHECK(writer.append(RecordingKind::Gap,3,0,"gap",error));
    CHECK(writer.append(RecordingKind::Snapshot,4,100,"snapshot-100",error));
    CHECK(writer.append(RecordingKind::PointJson,5,200,"point-200",error));
    CHECK(writer.close(error));

    ReplaySource source;
    CHECK(source.open(path,error));
    CHECK(source.isOpen() && source.size()==5 && source.timedEntryCount()==3);
    CHECK(source.statusText().contains("完整"));
    RecordingEntry entry;
    CHECK(source.next(entry) && entry.kind==RecordingKind::Config && source.position()==0);
    CHECK(source.next(entry) && entry.sequence==2);
    CHECK(source.previous(entry) && entry.sequence==1);
    CHECK(source.seekDeviceNs(150) && source.current() && source.current()->sequence==5);
    CHECK(source.seekDeviceNs(300) && source.current()->sequence==2);
    CHECK(!source.seekDeviceNs(301));
    CHECK(source.seekIndex(2) && source.current()->kind==RecordingKind::Gap);
    CHECK(ReplaySource::kindName(RecordingKind::FastEwf).contains("EWF1"));
    source.close();
    CHECK(!source.isOpen() && source.current()==nullptr);
    return 0;
}
