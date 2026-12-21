#include "dashboard_model.h"
#include "window.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QDragEnterEvent>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QPushButton>
#include <QSettings>
#include <QStackedWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>

using namespace monitor;
using namespace monitor::dash;

#define CHECK(expr) do { if (!(expr)) {qCritical() << #expr << "failed at" << __LINE__;return 1;} } while(false)

namespace {
// Deliver the same MIME data and widget events as a drag without relying
// on the OS drag loop (unavailable on the offscreen Qt platform).
bool drop(QWidget *surface,const Source &source,QPoint point) {
    QMimeData data;
    data.setData(mimeType,encodeMetric(source));
    QDragEnterEvent enter(point,Qt::CopyAction,&data,Qt::LeftButton,Qt::NoModifier);
    QApplication::sendEvent(surface,&enter);
    if (!enter.isAccepted()) return false;
    QDragMoveEvent move(point,Qt::CopyAction,&data,Qt::LeftButton,Qt::NoModifier);
    QApplication::sendEvent(surface,&move);
    QDropEvent release(point,Qt::CopyAction,&data,Qt::LeftButton,Qt::NoModifier);
    QApplication::sendEvent(surface,&release);
    QApplication::processEvents();
    return release.isAccepted();
}

void nameDialog(QString name) {
    QTimer::singleShot(0,qApp,[name]{
        if (auto *d=qobject_cast<QInputDialog *>(QApplication::activeModalWidget())) {
            d->setTextValue(name);
            d->accept();
        }
    });
}
void confirm(QMessageBox::ButtonRole role) {
    QTimer::singleShot(0,qApp,[role]{
        auto *box=qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        if (!box) return;
        for (auto *button:box->buttons()) if (box->buttonRole(button)==role) {
            button->click();
            return;
        }
        box->reject();
    });
}
} // namespace

int main(int argc,char **argv) {
    QApplication app(argc,argv);
    app.setQuitOnLastWindowClosed(false);
    QTemporaryDir isolated;
    CHECK(isolated.isValid());
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,isolated.path());
    QSettings::setPath(QSettings::IniFormat,QSettings::SystemScope,isolated.path());
    QSettings paths(QSettings::IniFormat,QSettings::UserScope,"EmbWave","desktop");
    const auto file=QFileInfo(paths.fileName()).absoluteDir().filePath("dashboards-demo.json");
    Window window;
    window.resize(1440,860);
    window.show();
    auto btn=[&](const char *name){return window.findChild<QPushButton *>(name);};
    auto field=[&](const char *name){return window.findChild<QLineEdit *>(name);};
    auto combo=[&](const char *name){return window.findChild<QComboBox *>(name);};
    auto widget=[&](const char *name){return window.findChild<QWidget *>(name);};
    auto shot=[&](QString name) {
        app.processEvents();
        const auto dir=qEnvironmentVariable("EMBWAVE_TEST_SCREENSHOTS");
        return dir.isEmpty() || window.grab().save(QDir(dir).filePath(name+".png"));
    };
    auto *stack=window.findChild<QStackedWidget *>("pages");
    auto *page=widget("dashboardPage");
    CHECK(page && stack && btn("nav2"));
    btn("nav2")->click();
    CHECK(btn("workspaceNew"));
    nameDialog("链路观测");
    btn("workspaceNew")->click();
    CHECK(page->property("editing").toBool() && page->property("chartCount")==0);
    CHECK(shot("empty"));
    auto *surface=widget("dashboardSurface");
    auto *tree=window.findChild<QTreeWidget *>("metricTree");
    auto *series=window.findChild<QListWidget *>("chartSeries");
    CHECK(surface && tree && tree->topLevelItemCount()==3 && series);
    field("metricSearch")->setText("Linux-PC");
    CHECK(tree->topLevelItem(0)->isHidden() && !tree->topLevelItem(2)->isHidden());
    field("metricSearch")->clear();
    DemoSource source;
    const auto samples=source.snapshot();
    const auto model=defaults(samples);
    const auto net=model.workspaces.first().charts.first();
    CHECK(drop(surface,net.sources.at(0),{12,12}));
    auto *top=widget("dashboardNetwork");
    CHECK(top && series->count()==1);
    CHECK(drop(surface,net.sources.at(1),top->geometry().center()));
    CHECK(series->count()==2 && top->accessibleDescription().contains("Linux-PC"));
    CHECK(drop(surface,net.sources.at(1),top->geometry().center()));
    CHECK(series->count()==2 && window.findChild<QLabel *>("workspaceHint")->text().contains("已添加"));
    confirm(QMessageBox::NoRole);
    CHECK(drop(surface,model.workspaces.first().charts.at(1).sources.first(),top->geometry().center()));
    CHECK(series->count()==2 && page->property("chartCount")==1);
    auto *automatic=window.findChild<QCheckBox *>("chartAuto");
    CHECK(automatic && automatic->isChecked());
    automatic->click();
    field("chartLow")->setText("250");
    field("chartHigh")->setText("249");
    CHECK(!btn("primary")->isEnabled());
    field("chartHigh")->setText("400");
    field("chartTitle")->setText("ADC 收发对比");
    combo("chartWindow")->setCurrentIndex(combo("chartWindow")->findData(30));
    window.findChild<QCheckBox *>("chartGrid")->click();
    window.findChild<QCheckBox *>("chartLegend")->click();
    btn("chartColor3")->click();
    CHECK(btn("primary")->isEnabled() && shot("range"));
    btn("primary")->click();
    Book saved;
    QString error;
    CHECK(load(file,saved,error) && saved.active==2 && saved.workspaces.size()==3);
    const auto first=saved.workspaces.at(2).charts.first();
    CHECK(first.low==250 && first.high==400 && !first.automatic && first.seconds==30);
    CHECK(!first.grid && !first.legend && first.title=="ADC 收发对比");
    CHECK(first.sources.size()==2 && first.sources.last().color!=amber);
    CHECK(btn("workspace2") && btn("workspace2")->text().contains("链路观测"));
    CHECK(combo("workspaceSelector")->currentIndex()==2);
    auto *horizon=combo("dashboardHorizon");
    CHECK(horizon && horizon->findData(600)==-1);
    horizon->setCurrentIndex(horizon->findData(10));
    CHECK(top->property("windowSeconds")==10);
    horizon->setCurrentIndex(0);
    CHECK(top->property("windowSeconds")==30);
    auto *zoom=window.findChild<QToolButton *>("dashboardZoom0");
    CHECK(zoom);
    app.processEvents();
    const int h=top->height();
    zoom->click();
    app.processEvents();
    CHECK(top->height()>h);
    zoom->click();
    app.processEvents();
    CHECK(top->height()==h);

    btn("editDashboard")->click();
    app.processEvents();
    auto geometry=[&](QWidget *view,QPoint start,QPoint delta) {
        QTest::mousePress(view,Qt::LeftButton,Qt::NoModifier,start);
        QTest::mouseRelease(view,Qt::LeftButton,Qt::NoModifier,start+delta);
        app.processEvents();
    };
    const auto corner=QPoint(top->width()-6,top->height()-6);
    const int width=top->width();
    geometry(top,corner,{-width/3,0});
    CHECK(top->width()<width);
    geometry(top,{20,16},{width/6,0});
    CHECK(top->x()>50);
    btn("dashboardCancel")->click();
    btn("editDashboard")->click();
    app.processEvents();
    CHECK(top->width()==width && top->x()<8);
    geometry(top,corner,{-width/3,0});
    geometry(top,{20,16},{width/6,0});
    btn("primary")->click();
    CHECK(load(file,saved,error));
    CHECK(saved.workspaces.at(2).charts.first().rect==QRect(2,0,8,5));
    nameDialog("采集对照");
    btn("workspaceRename")->click();
    CHECK(btn("workspace2")->text().contains("采集对照"));
    btn("editDashboard")->click();
    btn("chartRemoveSeries")->click();
    CHECK(series->count()==1);
    confirm(QMessageBox::RejectRole);
    btn("nav0")->click();
    CHECK(stack->currentIndex()==2 && btn("nav2")->isChecked() && series->count()==1);
    confirm(QMessageBox::DestructiveRole);
    btn("nav1")->click();
    CHECK(stack->currentIndex()==1);
    CHECK(btn("processAddOptions")->menu()->actions().size()==3);
    btn("processAdd")->click();
    CHECK(stack->currentIndex()==2 && page->property("chartCount")==2);
    confirm(QMessageBox::AcceptRole);
    btn("nav1")->click();
    CHECK(stack->currentIndex()==1);
    field("processSearch")->setText("tcp_sender");
    QTimer::singleShot(0,&app,[]{
        auto *d=qobject_cast<QInputDialog *>(QApplication::activeModalWidget());
        if (d) {d->setTextValue(d->comboBoxItems().first());d->accept();}
    });
    btn("processAdd")->click();
    CHECK(page->property("chartCount")==3);
    btn("primary")->click();
    CHECK(load(file,saved,error) && saved.workspaces.at(2).charts.size()==3);
    CHECK(shot("custom"));
    window.close();

    Window restored;
    restored.show();
    auto action=[&](const char *name){return restored.findChild<QPushButton *>(name);};
    action("nav2")->click();
    app.processEvents();
    CHECK(action("workspace2")->isChecked() && action("workspace2")->text().contains("采集对照"));
    CHECK(restored.findChild<QWidget *>("dashboardNetwork")->property("chartTitle")=="ADC 收发对比");
    action("editDashboard")->click();
    auto *replacement=restored.findChild<QComboBox *>("chartSource");
    const int sourceIndex=replacement->findText("Orin-02",Qt::MatchStartsWith);
    CHECK(sourceIndex>=0);
    replacement->setCurrentIndex(sourceIndex);
    CHECK(action("chartRebind")->isEnabled());
    auto *restoredTop=restored.findChild<QWidget *>("dashboardNetwork");
    CHECK(!restoredTop->accessibleDescription().contains("Orin-02"));
    action("chartRebind")->click();
    CHECK(restoredTop->accessibleDescription().contains("Orin-02"));
    action("dashboardCancel")->click();
    CHECK(!restoredTop->accessibleDescription().contains("Orin-02"));
    action("editDashboard")->click();
    action("chartDelete")->click();
    CHECK(restored.findChild<QWidget *>("dashboardPage")->property("chartCount")==2);
    confirm(QMessageBox::RejectRole);
    CHECK(!restored.close());
    action("dashboardCancel")->click();
    confirm(QMessageBox::YesRole);
    action("workspaceDelete")->click();
    CHECK(load(file,saved,error) && saved.workspaces.size()==2);
    CHECK(restored.findChild<QComboBox *>("workspaceSelector")->count()==2);
    CHECK(restored.close());
    return 0;
}
