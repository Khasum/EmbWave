#include "widgets.h"
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QScrollBar>
#include <QTableView>
#include <QTableWidget>
#include <QTest>

using namespace monitor;

#define CHECK(condition) do { if (!(condition)) { qCritical() << "Failed" << #condition << "at" << __LINE__; return 1; } } while(false)

namespace {
Process worker(int pid, double cpu, QString name="worker") {
    Process p;
    p.bootId="boot-a";
    p.name=name;
    p.pid=pid;
    p.started=pid*100;
    p.state="运行";
    p.runtimeSeconds=45;
    p.threads=pid;
    p.user="1000";
    p.cpu=cpu;
    p.rssMiB=15;
    p.path="/opt/worker";
    p.firstSeen=QDateTime::currentDateTime().addSecs(-45);
    p.lastSeen=p.firstSeen.addSecs(45);
    for (int i=0; i<46; ++i) p.sample(1000,1,true,false);
    return p;
}
} // namespace

int main(int argc,char **argv) {
    QApplication app(argc,argv);
    Snapshot snapshot;
    Device d;
    d.live=d.supportsPaths=true;
    d.collectorPid=100;
    d.name="A";
    d.bootId="boot-a";
    d.processes={worker(9,9),worker(100,155)};
    d.processes[0].user="root";
    for (int i=200; i<290; ++i) d.processes << worker(i,0,"background");
    snapshot.devices={d,d};
    snapshot.devices[1].name="B";
    auto &tasks=snapshot.devices[0].processes;
    const auto first=tasks.at(0).key(), second=tasks.at(1).key();

    ProcessPage page;
    page.setWorkspaces({"实时监控","进程联调","传感器检查"});
    page.resize(1150,655);
    page.show();
    page.refresh(snapshot,0);
    app.processEvents();
    const auto button=[&](const char *id){return page.findChild<QPushButton *>(id);};
    auto *table=page.findChild<QTableView *>("processTable");
    auto *search=page.findChild<QLineEdit *>("processSearch");
    auto *name=page.findChild<QLabel *>("processName");
    auto *users=page.findChild<QComboBox *>("processUserFilter");
    auto *status=page.findChild<QComboBox *>("processFilter");
    auto *window=page.findChild<QComboBox *>("processWindow");
    auto *cpu=page.findChild<QWidget *>("processCpu");
    auto *rss=page.findChild<QWidget *>("processRss");
    auto *threads=page.findChild<QWidget *>("processThreads");
    CHECK(table && name && users && search && status && window && cpu && rss && threads);
    auto *rows=table->model();
    const auto top=[&]{return rows->index(table->rowAt(0),1).data().toInt();};
    CHECK(rows->rowCount()==92 && top()==100);
    table->verticalScrollBar()->setValue(14);
    const int anchor=top();
    tasks.last().cpu=190;
    page.refresh(snapshot,0);
    CHECK(top()==anchor);
    search->setText("worker");
    CHECK(rows->rowCount()==2);
    table->sortByColumn(1,Qt::AscendingOrder);
    CHECK(rows->index(0,1).data().toInt()==9);
    table->sortByColumn(5,Qt::DescendingOrder);
    CHECK(rows->index(0,1).data().toInt()==100);
    users->setCurrentIndex(users->findData("root"));
    CHECK(rows->rowCount()==1 && name->property("pid").toInt()==9);
    status->setCurrentText("休眠");
    CHECK(rows->rowCount()==0);
    page.refresh(snapshot,0);
    CHECK(rows->rowCount()==0 && name->text()=="未选择进程");
    button("processReset")->click();
    CHECK(rows->rowCount()==92 && users->currentIndex()==0 && status->currentIndex()==0);

    page.selectProcess(9);
    CHECK(page.tracked(0).contains(first));
    CHECK(page.findChild<QLabel *>("processPath")->text()=="/opt/worker");
    tasks[0].path="/opt/" + QString("very-long-directory/").repeated(20) + "worker";
    page.refresh(snapshot,0);
    CHECK(button("processCopyPath")->isVisible());
    if (app.platformName()=="offscreen") {
        button("processCopyPath")->click();
        CHECK(app.clipboard()->text()==tasks.at(0).path);
        button("processCopy")->click();
        CHECK(app.clipboard()->text().contains(tasks.at(0).path));
    }
    bool added=false;
    page.addMetric=[&](int device,const Process &p,int workspace,int metric) {
        added=device==0 && p.key()==first && workspace==1 && metric==2;
    };
    auto *destinations=button("processAddOptions")->menu();
    CHECK(destinations && destinations->actions().size()==3);
    CHECK(destinations->actions().at(2)->menu()->title().contains("传感器检查"));
    destinations->popup(page.mapToGlobal(QPoint(50,50)));
    auto *submenu=destinations->actions().at(1)->menu();
    CHECK(submenu && submenu->actions().size()==3 && submenu->title().contains("进程联调"));
    submenu->actions().at(2)->trigger();
    destinations->close();
    CHECK(added);
    for (auto *chart : {cpu,rss,threads}) {
        CHECK(chart->property("validSamples").toInt()==46);
        CHECK(chart->property("sampleSlots").toInt()==61);
    }
    window->setCurrentIndex(window->findData(600));
    CHECK(cpu->property("validSamples").toInt()==46 && cpu->property("sampleSlots").toInt()==601);
    tasks[0].sample(1000,1,true,true);
    page.refresh(snapshot,0);
    CHECK(cpu->property("validSamples").toInt()==47);
    button("processPin")->click();
    search->setText("100");
    users->setCurrentIndex(users->findData("1000"));
    search->setText("worker");
    CHECK(rows->rowCount()==1 && name->property("pid").toInt()==9);
    CHECK(page.tracked(0).contains(first) && page.tracked(0).contains(second));
    page.refresh(snapshot,1);
    CHECK(!button("processPin")->isChecked() && page.tracked(0).contains(first));
    page.selectProcess(100);
    CHECK(page.tracked(1).contains(second));
    page.refresh(snapshot,0);
    CHECK(button("processPin")->isChecked() && name->property("started").toLongLong()==first.started);
    CHECK(window->currentData().toInt()==600 && rows->rowCount()==1);

    // The same PID and start counter can occur after reboot.
    tasks[0].exited=true;
    tasks[0].exitReason="设备重启";
    tasks[0].exitedAt=tasks[0].lastSeen.addSecs(1);
    tasks.append(worker(9,240));
    tasks.last().bootId="boot-b";
    snapshot.devices[0].bootId="boot-b";
    snapshot.devices[0].processEvents={{first,tasks[0].exitedAt,"worker","设备重启",true}};
    page.refresh(snapshot,0);
    CHECK(name->property("bootId").toString()=="boot-a" && !button("processAdd")->isEnabled());
    CHECK(!button("processAddOptions")->isEnabled() && cpu->property("lastValue").toDouble()==9);
    CHECK(page.findChild<QLabel *>("processTiming")->text().contains("回看"));
    page.selectProcess(9);
    CHECK(name->property("bootId").toString()=="boot-b" && cpu->property("lastValue").toDouble()==240);
    CHECK(button("processAddOptions")->isEnabled());
    auto *lines=page.findChild<QLabel *>("processEvents");
    CHECK(lines && lines->text().contains("worker"));
    app.processEvents();
    QTest::mouseClick(lines,Qt::LeftButton,Qt::NoModifier,QPoint(60,lines->height()/2));
    CHECK(name->property("bootId").toString()=="boot-a");
    page.selectProcess(9);
    button("processAllEvents")->click();
    app.processEvents();
    auto *events=page.findChild<QTableWidget *>("processEventTable");
    CHECK(events && events->rowCount()==1);
    QTest::mouseClick(events->viewport(),Qt::LeftButton,Qt::NoModifier,events->visualRect(events->model()->index(0,0)).center());
    CHECK(name->property("bootId").toString()=="boot-a" && cpu->property("lastValue").toDouble()==9);
    button("processPin")->click();
    tasks.removeFirst();
    page.refresh(snapshot,0);
    CHECK(name->text()=="实例已过期" && cpu->property("validSamples").toInt()==0);
    CHECK(!button("processCopy")->isEnabled() && !button("processAdd")->isEnabled());
    button("processDetailsToggle")->click();
    CHECK(!cpu->isVisible());
    page.selectProcess(9);
    CHECK(cpu->isVisible() && name->property("bootId").toString()=="boot-b");
    button("processAllEvents")->click();
    page.hide();
    CHECK(!page.findChild<QDialog *>("processEventDialog")->isVisible());
    return 0;
}
