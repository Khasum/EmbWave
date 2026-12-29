#include "frame_timeline.h"
#include <QApplication>
#include <QTest>

using namespace monitor;
#define CHECK(x) do { if (!(x)) { qCritical("timeline assertion at %d",__LINE__); return 1; } } while(false)

int main(int argc,char **argv) {
    QApplication app(argc,argv);
    FrameTimeline timeline;
    timeline.resize(900,260);
    const QStringList tags{"A","B","C"};
    FrameRow first;
    first.id=1; first.key="101";
    first.hits={{{1,100000}},{{2,160000}},{{3,210000}}};
    first.firstNs=100000; first.lastNs=210000;
    FrameRow second;
    second.id=2; second.key="102";
    second.hits={{{4,220000}},{{5,290000}},{{6,360000}}};
    second.firstNs=220000; second.lastNs=360000;
    quint64 pickedId=0; int pickedLane=-1;
    timeline.framePicked=[&](quint64 id,int lane){pickedId=id;pickedLane=lane;};
    timeline.setFrames(tags,{first,second},2,1);
    timeline.show();
    QTest::qWait(20);
    // The left label of the first visible row selects its frame.
    QTest::mouseClick(&timeline,Qt::LeftButton,Qt::NoModifier,QPoint(20,40));
    CHECK(pickedId==1 && pickedLane==0);
    pickedId=pickedLane=-1;
    // The first stage bar lies between 100 and 160 μs on the common axis.
    QTest::mouseClick(&timeline,Qt::LeftButton,Qt::NoModifier,QPoint(250,40));
    CHECK(pickedId==1 && pickedLane==1);
    // The track view keeps the same frame callback while exposing stage
    // labels suitable for a cross-thread pipeline view.
    pickedId=pickedLane=-1;
    timeline.setTrackLabels({"A   ·   tx / TID 11","B   ·   worker / TID 12","C   ·   rx / TID 13"});
    timeline.setTrackMode(true);
    timeline.setFrames(tags,{first,second},2,1);
    timeline.update();
    QTest::qWait(20);
    QTest::mouseClick(&timeline,Qt::LeftButton,Qt::NoModifier,QPoint(20,40));
    CHECK(pickedId==2 && pickedLane==0);
    pickedId=pickedLane=-1;
    // First track's first frame spans 100–160 μs on the common axis.
    QTest::mouseClick(&timeline,Qt::LeftButton,Qt::NoModifier,QPoint(250,40));
    CHECK(pickedId==1 && pickedLane==0);
    // Keep the retained-window bound practical for a full 4,096-frame view.
    QList<FrameRow> retained;
    retained.reserve(FrameHistory::capacity);
    for (quint64 i=1;i<=FrameHistory::capacity;++i) {
        const auto base=100000+i*1000;
        FrameRow row;
        row.id=i;
        row.key=QString::number(i);
        row.hits={{{i,base}},{{i,base+60}},{{i,base+110}}};
        row.firstNs=base;
        row.lastNs=base+110;
        retained.append(row);
    }
    timeline.setFrames(tags,retained,FrameHistory::capacity,1);
    timeline.setTrackMode(true);
    timeline.setComparison(1,2);
    timeline.update();
    QTest::qWait(20);
    CHECK(!timeline.grab().isNull());
    return 0;
}
