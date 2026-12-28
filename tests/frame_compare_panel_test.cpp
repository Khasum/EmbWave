#include "frame_compare_panel.h"

#include <QApplication>
#include <QComboBox>
#include <QJsonArray>
#include <QJsonObject>
#include <QPushButton>
#include <QTableWidget>
#include <QTest>

using namespace monitor;

#define CHECK(x) do { if (!(x)) { qCritical("frame compare panel assertion at %d",__LINE__); return 1; } } while (false)

int main(int argc,char **argv) {
    QApplication app(argc,argv);
    PointGroup group;
    auto &track=group.tracks["decode"];
    track.capture={{0,"counter","uint64_t","stack",{},"u",8}};
    track.history=PointHistory(1,1);
    QJsonArray events;
    events.append(QJsonArray{QStringLiteral("1000"),0,QJsonArray{QStringLiteral("18446744073709551615")}});
    events.append(QJsonArray{QStringLiteral("2000"),0,QJsonArray{QStringLiteral("18446744073709551614")}});
    QJsonObject frame{{"hits",QStringLiteral("2")},{"lost",QStringLiteral("0")},
                      {"throttle",QStringLiteral("0")},{"events",events}};
    CHECK(track.history.append(frame,false));
    FrameRow first{1,"1",{},{{{1,1000}}},1000,1000,false};
    FrameRow second{2,"2",{},{{{2,2000}}},2000,2000,false};
    FrameCompareDialog dialog(nullptr,group,{first,second},{"decode"},1,2);
    dialog.show();
    QTest::qWait(20);
    auto *zero=dialog.findChild<QComboBox*>("frameCompareZero");
    auto *table=dialog.findChild<QTableWidget*>("frameCompareTable");
    auto *locate=dialog.findChild<QPushButton*>("frameCompareLocateSecond");
    CHECK(zero && table && locate && zero->count()==1);
    CHECK(table->rowCount()==2);
    CHECK(table->item(1,3) && table->item(1,3)->text()==QStringLiteral("−1"));
    quint64 id=0; int lane=-1;
    dialog.locate=[&](quint64 picked,int pickedLane){id=picked;lane=pickedLane;};
    locate->click();
    CHECK(id==2 && lane==0);
    dialog.close();
    return 0;
}
