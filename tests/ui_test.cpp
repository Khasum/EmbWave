#include "window.h"
#include "widgets.h"
#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QStackedWidget>
#include <QTableView>
#include <QTableWidget>
#include <QTabWidget>
#include <QTest>

#define CHECK(condition) do { if (!(condition)) { qCritical() << #condition << "failed at" << __LINE__; return 1; } } while(false)

int main(int argc, char **argv)
{
    QApplication app(argc,argv);
    app.setProperty("testMode",true);
    app.setQuitOnLastWindowClosed(false);
    monitor::Window window;
    window.resize(1440,860);
    window.show();
    app.processEvents();
    auto btn = [&](const char *name){return window.findChild<QPushButton *>(name);};
    auto shot = [&](QString name) {
        app.processEvents();
        auto dir=qEnvironmentVariable("EMBWAVE_TEST_SCREENSHOTS");
        if (dir.isEmpty()) return true;
        return window.grab().save(QDir(dir).filePath(name+".png"));
    };
    auto *stack=window.findChild<QStackedWidget *>("pages");
    CHECK(stack && stack->currentIndex()==0);
    CHECK(shot("overview"));
    auto *fleet=window.findChild<QTableWidget *>("fleet");
    auto *nic=window.findChild<QComboBox *>("interfaceSelector");
    auto *units=window.findChild<QComboBox *>("rateUnit");
    CHECK(fleet && fleet->rowCount()==3 && nic && units);
    btn("pause")->click();
    const double tx=fleet->item(0,5)->data(Qt::UserRole).toDouble();
    CHECK(tx>300);
    units->setCurrentIndex(1);
    CHECK(fleet->item(0,5)->data(Qt::UserRole).toDouble()==tx*8);
    nic->setCurrentIndex(nic->findData("lo"));
    CHECK(nic->currentIndex()>0 && fleet->item(0,5)->data(Qt::UserRole).toDouble()<5);
    fleet->selectRow(1);
    CHECK(btn("device1")->isChecked() && nic->currentIndex()==0);
    btn("device0")->click();
    CHECK(fleet->currentRow()==0 && nic->currentData().toString()=="lo");
    nic->setCurrentIndex(0);
    units->setCurrentIndex(0);
    CHECK(fleet->item(0,5)->data(Qt::UserRole).toDouble()==tx);
    CHECK(btn("metricDetails"));
    btn("metricDetails")->click();
    auto *metrics=window.findChild<QDialog *>("deviceDetails");
    auto *tabs=window.findChild<QTabWidget *>("metricTabs");
    CHECK(metrics && metrics->isVisible() && tabs && tabs->count()==4);
    tabs->setCurrentIndex(1);
    auto *cores=metrics->findChild<QTableWidget *>("coreMetrics");
    auto *trend=metrics->findChild<QWidget *>("coreTrend");
    CHECK(cores && cores->rowCount()>=2 && trend);
    cores->selectRow(1);
    CHECK(trend->accessibleName().startsWith("cpu1"));
    tabs->setCurrentIndex(2);
    CHECK(metrics->findChild<QTableWidget *>("networkMetrics")->rowCount()==4);
    tabs->setCurrentIndex(3);
    CHECK(metrics->findChild<QTableWidget *>("filesystemMetrics")->rowCount()>=1);
    metrics->close();
    btn("pause")->click();
    CHECK(btn("nav1"));
    btn("nav1")->click();
    CHECK(stack->currentIndex()==1);
    auto *grid=window.findChild<QTableView *>("processTable");
    auto *search=window.findChild<QLineEdit *>("processSearch");
    auto *name=window.findChild<QLabel *>("processName");
    CHECK(grid && search && name && grid->model()->rowCount()>=14);
    CHECK(shot("processes"));
    auto *events=window.findChild<QLabel *>("processEvents");
    CHECK(events && events->text().contains('\n') && events->height()>=events->sizeHint().height());
    search->setText("2831");
    CHECK(grid->model()->rowCount()==1 && name->text()=="adc_forwarder");
    CHECK(btn("processPin"));
    btn("processPin")->click();
    search->setText("tcp_sender");
    CHECK(name->text()=="adc_forwarder");
    btn("processPin")->click();
    CHECK(name->text()=="tcp_sender");
    search->clear();
    CHECK(btn("nav2"));
    btn("nav2")->click();
    CHECK(stack->currentIndex()==2 && shot("dashboard"));
    CHECK(btn("editDashboard"));
    btn("editDashboard")->click();
    CHECK(!btn("editDashboard")->isVisible() && shot("edit"));
    auto *left=window.findChild<QComboBox *>("dashboardLeftSource");
    auto *right=window.findChild<QComboBox *>("dashboardRightSource");
    CHECK(left && right && left->currentIndex()>=0 && right->currentIndex()>=0);
    const auto previousRight=right->currentText();
    CHECK(btn("dashboardSwap") && btn("primary") && btn("dashboardCancel"));
    btn("dashboardSwap")->click();
    CHECK(left->currentText()==previousRight);
    btn("primary")->click();
    btn("editDashboard")->click();
    CHECK(left->currentText()==previousRight);
    btn("dashboardSwap")->click();
    btn("dashboardCancel")->click();
    btn("editDashboard")->click();
    CHECK(left->currentText()==previousRight);
    CHECK(btn("themeSwitch"));
    const auto before=window.palette().color(QPalette::Window);
    btn("themeSwitch")->click();
    CHECK(before!=window.palette().color(QPalette::Window));
    CHECK(stack->currentIndex()==2 && shot("light"));
    btn("themeSwitch")->click();
    CHECK(btn("workspace1") && btn("nav0") && btn("device1"));
    btn("workspace1")->click();
    CHECK(stack->currentIndex()==2 && shot("radar"));
    btn("nav0")->click();
    btn("device1")->click();
    btn("nav1")->click();
    CHECK(name->text()=="radar_proc");
    CHECK(btn("processAdd"));
    btn("processAdd")->click();
    CHECK(stack->currentIndex()==2 && !btn("editDashboard")->isVisible());
    CHECK(btn("nav0") && btn("pause") && btn("disconnectDemo"));
    btn("nav0")->click();
    btn("disconnectDemo")->click();
    CHECK(shot("offline"));
    btn("disconnectDemo")->click();
    btn("pause")->click();
    CHECK(btn("pause")->isChecked());
    CHECK(!btn("disconnectDemo")->isEnabled());
    btn("pause")->click();
    CHECK(!btn("pause")->isChecked());
    window.resize(1100,680);
    CHECK(shot("compact"));
    btn("workspace0")->click();
    CHECK(shot("compact-edit"));

    // A third online device must not change the cadence of unrelated charts.
    // Once an offline source has aged out, its old peak must not set the scale.
    monitor::DashboardPage dashboard;
    monitor::DemoSource source;
    auto snapshot=source.snapshot();
    for(auto &d:snapshot.devices) {
        d.live=true;
        d.collectorPid=d.processes.first().pid;
    }
    auto &a=snapshot.devices[0];
    auto &b=snapshot.devices[1];
    snapshot.devices[2].intervalMs=500;
    b.rx=0.25;
    b.rxHistory.fill(b.rx,61);
    dashboard.refresh(snapshot,0);
    CHECK(dashboard.cadence()=="1 s");
    b.intervalMs=500;
    dashboard.refresh(snapshot,0);
    CHECK(dashboard.cadence()=="混合周期");
    a.online=false;
    a.displayAge=61;
    dashboard.refresh(snapshot,0);
    auto *network=dashboard.findChild<QWidget *>("dashboardNetwork");
    CHECK(network && network->accessibleDescription().contains("250.0 kB/s"));
    CHECK(dashboard.cadence()=="500 ms");
    dashboard.forgetDevice(0,true);
    snapshot.devices.removeFirst();
    dashboard.refresh(snapshot,0);
    CHECK(network->accessibleDescription().contains("待匹配"));
    CHECK(network->accessibleDescription().contains("Orin-02"));

    // A manual binding must not follow an identically named process on
    // reboot, even if PID and start ticks are both recycled.
    monitor::DashboardPage bound;
    auto original=source.snapshot();
    auto &device=original.devices[0];
    const auto old=device.processes.first().key();
    device.live=true;
    device.collectorPid=old.pid;
    original.devices.removeLast();
    original.devices.removeLast();
    bound.refresh(original,0);
    bound.addProcess(0,device.processes.at(2),1);
    auto *save=bound.findChild<QPushButton *>("primary");
    auto *chart=bound.findChild<QWidget *>("dashboardCpuRight");
    CHECK(save && chart && chart->accessibleName().endsWith("RSS"));
    save->click();
    auto &task=device.processes[2];
    const auto watched=task.key();
    CHECK(bound.tracked(0).contains(watched));
    task.finish(QDateTime::currentDateTime(),"设备重启");
    auto next=task;
    next.exited=false;
    next.bootId="another-boot";
    device.processes.append(next);
    bound.refresh(original,0);
    CHECK(chart->accessibleDescription().contains("已退出") && !bound.tracked(0).contains(next.key()));
    device.processes.removeAt(2);
    bound.refresh(original,0);
    CHECK(chart->accessibleDescription().contains("待匹配"));
    bound.addProcess(0,device.processes.last(),2);
    CHECK(chart->accessibleName().endsWith("线程数"));
    save->click();
    CHECK(bound.tracked(0).contains(next.key()) && !bound.tracked(0).contains(watched));
    return 0;
}
