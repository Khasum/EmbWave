#include "window.h"
#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QStackedWidget>
#include <QTableView>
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
    return 0;
}
