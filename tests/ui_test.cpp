#include "window.h"
#include "build_info.h"
#include <QAction>
#include <QTextBrowser>
#include "health_panel.h"
#include "monitor.h"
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
    {
        monitor::HealthPanel panel;
        monitor::Device d;
        panel.refresh(d);
        auto label = [&](const char *name) { return panel.findChild<QLabel *>(name); };
        auto *reasons = label("scanReasons");
        auto *metadata = label("scanMetadata");
        CHECK(reasons && metadata && reasons->isHidden() && metadata->isHidden());
        d.sequence = 1;
        d.collectorVersion = monitor::clientVersion;
        d.processesComplete = false;
        panel.refresh(d);
        CHECK(label("collectorHealth")->text().contains(QString("采集器 v%1").arg(d.collectorVersion)));
        CHECK(!label("collectorHealth")->text().contains("%11"));
        CHECK(!reasons->isHidden() && reasons->text().contains("未提供") && metadata->isHidden());
        CHECK(label("clockRate")->text().contains("至少 30 秒"));
        d.processHealth.available = true;
        d.processHealth.disabled = true;
        d.timing.driftPpm = 1234;
        panel.refresh(d);
        CHECK(reasons->isHidden() && label("processHealth")->text().contains("未扫描进程"));
        CHECK(label("clockReference")->text().contains("不可用"));
        d.processHealth.disabled = false;
        d.skippedProcesses = 2;
        d.processHealth.incomplete = 1;
        d.processHealth.skipped = 2;
        d.processHealth.current.vanished = 2;
        d.processHealth.current.uidMissing = 1;
        d.processHealth.total = d.processHealth.current;
        d.timing.monoVsRawPpm = 1236;
        d.timing.rawVsPcPpm = -2;
        panel.refresh(d);
        CHECK(label("processHealth")->text().contains("累计缺测 1 帧 / 2 行"));
        CHECK(!reasons->isHidden() && reasons->text().count("读取时消失 2") == 2);
        CHECK(!metadata->isHidden() && metadata->text().contains("本帧 UID 1"));
        CHECK(label("clockRate")->text().contains("+1234 ppm"));
        CHECK(label("clockReference")->text().contains("-2 ppm"));
    }
    monitor::Window window;
    window.resize(1440,860);
    window.show();
    app.processEvents();
    {
        auto action = [&](const char *name) { return window.findChild<QAction *>(name); };
        CHECK(action("helpGuide") && action("helpLicense") && action("helpCompatibility") &&
              action("helpNotices") && action("helpAbout"));
        action("helpGuide")->trigger();
        auto *dialog = window.findChild<QDialog *>("helpDialog");
        CHECK(dialog && dialog->isVisible());
        auto *text = dialog->findChild<QTextBrowser *>("helpText");
        CHECK(text && text->toPlainText().contains("使用指南") && text->toPlainText().contains("SSH"));
        text->anchorClicked(QUrl("compatibility.md"));
        CHECK(text->toPlainText().contains("兼容性与限制"));
        const auto contents = text->toPlainText();
        text->anchorClicked(QUrl("file:///not-a-help-topic"));
        CHECK(text->toPlainText() == contents);
        action("helpLicense")->trigger();
        CHECK(text->toPlainText().contains("MIT License") && text->toPlainText().contains("Khasum"));
        dialog->close();
    }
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
    auto *title=window.findChild<QLineEdit *>("chartTitle");
    CHECK(title && btn("primary") && btn("dashboardCancel"));
    title->setText("双端链路监测");
    btn("primary")->click();
    btn("editDashboard")->click();
    CHECK(title->text()=="双端链路监测");
    title->setText("临时修改");
    btn("dashboardCancel")->click();
    btn("editDashboard")->click();
    CHECK(title->text()=="双端链路监测");
    CHECK(btn("themeSwitch"));
    const auto before=window.palette().color(QPalette::Window);
    btn("themeSwitch")->click();
    CHECK(before!=window.palette().color(QPalette::Window));
    CHECK(stack->currentIndex()==2 && shot("light"));
    btn("themeSwitch")->click();
    btn("dashboardCancel")->click();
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
    btn("dashboardCancel")->click();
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
    btn("editDashboard")->click();
    CHECK(shot("compact-edit"));
    btn("dashboardCancel")->click();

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
    dashboard.refresh(snapshot);
    CHECK(dashboard.cadence()=="1 s");
    b.intervalMs=500;
    dashboard.refresh(snapshot);
    CHECK(dashboard.cadence()=="混合周期");
    a.online=false;
    a.displayAge=61;
    dashboard.refresh(snapshot);
    auto *network=dashboard.findChild<QWidget *>("dashboardNetwork");
    CHECK(network && network->accessibleDescription().contains("250.0 kB/s"));
    CHECK(dashboard.cadence()=="500 ms");
    snapshot.devices.removeFirst();
    dashboard.refresh(snapshot);
    CHECK(network->accessibleDescription().contains("待匹配"));
    CHECK(network->accessibleDescription().contains("Orin-02"));

    // A manual binding must not follow an identically named process on
    // reboot, even if PID and start ticks are both recycled.
    monitor::DashboardPage bound;
    auto original=source.snapshot();
    original.devices.removeLast();
    original.devices.removeLast();
    auto &device=original.devices[0];
    const auto old=device.processes.first().key();
    device.live=true;
    device.collectorPid=old.pid;
    bound.refresh(original);
    bound.addProcess(0,device.processes.at(2),1);
    auto *save=bound.findChild<QPushButton *>("primary");
    auto *chart=bound.findChild<QWidget *>("dashboardChart3");
    CHECK(save && chart && chart->accessibleName().contains("RSS"));
    save->click();
    auto &task=original.devices[0].processes[2];
    const auto watched=task.key();
    CHECK(bound.tracked(0).contains(watched));
    task.finish(QDateTime::currentDateTime(),"设备重启");
    auto next=task;
    next.exited=false;
    next.bootId="another-boot";
    original.devices[0].processes.append(next);
    bound.refresh(original);
    CHECK(chart->accessibleDescription().contains("已退出") && !bound.tracked(0).contains(next.key()));
    original.devices[0].processes.removeAt(2);
    bound.refresh(original);
    CHECK(chart->accessibleDescription().contains("待匹配"));
    bound.addProcess(0,original.devices.at(0).processes.last(),2);
    auto *threads=bound.findChild<QWidget *>("dashboardChart4");
    CHECK(threads && threads->accessibleName().contains("线程数"));
    save->click();
    CHECK(bound.tracked(0).contains(next.key()) && bound.tracked(0).contains(watched));
    return 0;
}
