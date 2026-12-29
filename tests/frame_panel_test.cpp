#include "frame_panel.h"
#include <QApplication>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QLabel>
#include <QPushButton>
#include <QTimer>
#include <QTreeWidget>
#include <QJsonArray>
#include <QTest>

using namespace monitor;
#define CHECK(x) do {if(!(x)){qCritical("frame panel assertion at %d",__LINE__);return 1;}}while(0)

int main(int argc,char **argv) {
    QApplication app(argc,argv);
    PointGroup group;
    const QStringList tags{"A","B","C","D"};
    for (const auto &tag:tags) {
        auto &p=group.tracks[tag];
        p.tid=1;
        p.thread="worker";
        p.source.offset=100;
        p.chosen={{0,"frame_id","uint64_t","x0",{},"u",8},{1,"epoch","uint32_t","x1",{},"u",4}};
    }
    FramePanel panel(group);
    panel.resize(1250,480);
    panel.show();
    QString tag;
    quint64 selected=0;
    panel.selected=[&](const QString &t,quint64 id){tag=t;selected=id;};
    bool checks=false;
    QTimer::singleShot(0,&panel,[&]{
        auto *dialog=QApplication::activeModalWidget();
        auto *ok=dialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok);
        checks=ok->isEnabled();
        for (const auto &key:tags) {
            dialog->findChild<QComboBox*>("frameQualifier_"+key)->setCurrentIndex(2);
            checks&=ok->isEnabled()==(key=="D");
        }
        if (ok->isEnabled()) ok->click();else dialog->close();
    });
    CHECK(panel.configure() && checks);
    QList<FrameLane> lanes;
    CHECK(panel.resolve(lanes).isEmpty() && lanes.size()==4);
    group.tracks["B"].chosen.swapItemsAt(0,1);
    CHECK(panel.resolve(lanes).isEmpty() && lanes[1].key==1 && lanes[1].qualifier==0);
    group.tracks["B"].enabled=false;
    CHECK(!panel.resolve(lanes).isEmpty());
    group.tracks["B"].enabled=true;
    group.tracks["B"].chosen.swapItemsAt(0,1);
    CHECK(panel.resolve(lanes).isEmpty());
    auto acknowledge=[&](){
        for (const auto &name:tags)
            if (!group.acknowledge({{"tag",name},{"tid",1},{"offset","100"},{"pc","500"},
                                   {"every",1},{"ids",QJsonArray{0,1}}})) return false;
        return true;
    };
    CHECK(acknowledge() && group.begin(4,lanes));
    panel.started();
    auto send=[&](QString t,quint64 stamp,QString epoch="0") {
        auto n=group.tracks.at(t).history.received()+1;
        QJsonArray row{QString::number(stamp),0,QJsonArray{"18426",epoch}};
        return group.ingest({{"tag",t},{"type","events"},{"hits",QString::number(n)},
                            {"lost","0"},{"throttle","0"},{"events",QJsonArray{row}}});
    };
    auto *stages=panel.findChild<QTreeWidget*>("frameStages");
    auto *total=panel.findChild<QLabel*>("frameTotal");
    auto *timelineMode=panel.findChild<QPushButton*>("frameTimelineMode");
    auto *trackMode=panel.findChild<QPushButton*>("frameTrackMode");
    CHECK(stages && total && timelineMode && trackMode && !trackMode->isEnabled());
    CHECK(send("D",133001) && send("B",32001) && send("A",1));
    CHECK(panel.locate("B",1) && selected==1 && tag=="B");
    CHECK(total->property("ns").toULongLong()==133000);
    CHECK(stages->topLevelItem(2)->text(5)=="缺测");
    CHECK(send("C",118001) && panel.locate("C",1));
    timelineMode->click();
    CHECK(timelineMode->isChecked() && timelineMode->text()=="单帧阶段图");
    CHECK(!trackMode->isEnabled() && !trackMode->isChecked());
    timelineMode->click();
    CHECK(!timelineMode->isChecked() && timelineMode->text()=="连续时间线");
    CHECK(trackMode->isEnabled());
    trackMode->click();
    CHECK(trackMode->isChecked());
    timelineMode->click();
    CHECK(timelineMode->isChecked() && !trackMode->isEnabled() && !trackMode->isChecked());
    CHECK(stages->topLevelItem(2)->data(4,Qt::UserRole).toULongLong()==86000);
    CHECK(send("C",118001));
    panel.refresh(true);
    CHECK(tag=="C" && selected==1 && !stages->topLevelItem(2)->data(4,Qt::UserRole).isValid());
    CHECK(panel.locate("C",2) && selected==2);
    CHECK(total->property("ns").toULongLong()==133000);
    CHECK(send("A",140001,"1") && send("D",140501,"1") && panel.locate("D",2));
    CHECK(total->property("ns").toULongLong()==500);
    group.interrupt("disconnect");
    CHECK(panel.locate("A",1));
    CHECK(acknowledge() && !group.begin(3,lanes) && panel.locate("A",1));
    CHECK(group.begin(4,lanes));
    panel.started();
    CHECK(!panel.locate("A",1) && stages->topLevelItemCount()==0);
    bool released=false;
    panel.resumed=[&]{released=true;};
    CHECK(send("A",1) && panel.locate("A",1));
    panel.hide();
    for (int i=0;i<FrameHistory::capacity;++i) {
        const auto number=QString::number(i+2);
        QJsonArray row{number,0,QJsonArray{number,"1"}};
        CHECK(group.ingest({{"tag","A"},{"type","events"},{"hits",number},
                            {"lost","0"},{"throttle","0"},{"events",QJsonArray{row}}}));
    }
    CHECK(!group.frames.locate("A",1));
    panel.show();
    panel.revisit();
    CHECK(released && !total->property("ns").isValid() && stages->topLevelItemCount()==0);
    return 0;
}
