#include "recording.h"
#include "replay_dialog.h"
#include "watch_chart.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTest>
#include <QTimer>
#include <QTabWidget>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QToolButton>
#include <QtEndian>
#include <cstdio>

using namespace monitor;

#define CHECK(x) do { \
    if (!(x)) { std::fprintf(stderr,"replay UI assertion at %d: %s\n",__LINE__,#x); return 1; } \
} while (false)

static QByteArray fastBlock() {
    QByteArray bytes(56,Qt::Uninitialized);
    bytes.replace(0,4,"EWF1");
    auto put32=[&](int offset,quint32 value) {
        qToLittleEndian<quint32>(value,reinterpret_cast<uchar *>(bytes.data()+offset));
    };
    auto put64=[&](int offset,quint64 value) {
        qToLittleEndian<quint64>(value,reinterpret_cast<uchar *>(bytes.data()+offset));
    };
    put32(4,1);put32(8,1000);put32(12,1);put32(16,1);put32(20,0);
    put64(24,1);put64(32,100);put32(40,0);put32(44,0);put64(48,42);
    return bytes;
}

int main(int argc,char **argv) {
    QApplication app(argc,argv);
    QTemporaryDir dir;
    CHECK(dir.isValid());
    const auto path=dir.filePath("ui.ewr");
    QString error;
    RecordingWriter writer;
    CHECK(writer.open(path,QJsonObject{{"sessionId","ui-test"},{"arch","x86_64"}},error));
    const QJsonObject catalog{{"type","catalog"},{"fast",1},{"variables",QJsonArray{
        QJsonObject{{"name","x"},{"type","uint32"},{"kind","u"},{"size",4}}}}};
    const QJsonObject config{{"type","fast-config"},{"revision",1},{"periodUs",1000},
                             {"count",0},{"ids",QJsonArray{0}}};
    const QJsonObject pointConfig{{"type","point-config"},{"buildId","build1"},
                                  {"command","GROUP build1 A:1:123:16:2:0"}};
    const QJsonObject locals{{"type","locals"},{"buildId","build1"},{"offset","16"},
                             {"fields",QJsonArray{
                                 QJsonObject{{"id",0},{"name","frame_id"},{"type","uint64"},
                                              {"location","stack+0"},{"reason",""},
                                              {"kind","u"},{"bytes",8}}}},{"note",""}};
    const QJsonObject pointEvents{{"type","events"},{"tag","A"},{"hits","2"},
                                  {"lost","0"},{"throttle","0"},{"events",QJsonArray{
                                       QJsonArray{"100",3,QJsonArray{"1"}},
                                       QJsonArray{"200",4,QJsonArray{"20"}}}}};
    CHECK(writer.append(RecordingKind::Config,1,0,QJsonDocument(catalog).toJson(QJsonDocument::Compact),error));
    CHECK(writer.append(RecordingKind::Config,2,0,QJsonDocument(config).toJson(QJsonDocument::Compact),error));
    CHECK(writer.append(RecordingKind::Config,3,0,QJsonDocument(pointConfig).toJson(QJsonDocument::Compact),error));
    CHECK(writer.append(RecordingKind::FastEwf,4,100,fastBlock(),error));
    CHECK(writer.append(RecordingKind::PointJson,5,0,QJsonDocument(locals).toJson(QJsonDocument::Compact),error));
    CHECK(writer.append(RecordingKind::PointJson,6,200,QJsonDocument(pointEvents).toJson(QJsonDocument::Compact),error));
    CHECK(writer.append(RecordingKind::Snapshot,7,300,"snapshot",error));
    CHECK(writer.append(RecordingKind::Gap,8,0,"gap",error));
    CHECK(writer.close(error));
    ReplayDialog dialog(path);
    auto *table=dialog.findChild<QTableWidget *>();
    auto *details=dialog.findChild<QPlainTextEdit *>();
    auto *tabs=dialog.findChild<QTabWidget *>();
    CHECK(table && table->rowCount()==8 && table->columnCount()==5 && details && tabs);
    CHECK(tabs->count()==5 && tabs->tabText(1).contains("Watch") && tabs->tabText(2).contains("采集点") &&
          tabs->tabText(3).contains("源码") && tabs->tabText(4).contains("连续"));
    auto *watch=dialog.findChild<QWidget *>("replayWatchChart");
    auto *watchSummary=dialog.findChild<QLabel *>("replayWatchSummary");
    auto *watchCursor=dialog.findChild<QLabel *>("replayWatchCursorSummary");
    auto *watchRange=dialog.findChild<QLabel *>("replayWatchRangeSummary");
    auto *watchVariables=dialog.findChild<QToolButton *>("replayWatchVariables");
    auto *watchFollow=dialog.findChild<QCheckBox *>("replayWatchFollow");
    auto *points=dialog.findChild<QTableWidget *>("replayPointTable");
    auto *timeline=dialog.findChild<QWidget *>("replayFrameTimeline");
    auto *sources=dialog.findChild<QTableWidget *>("replaySourceTable");
    auto *compare=dialog.findChild<QPushButton *>("replayFrameCompare");
    auto *latest=dialog.findChild<QPushButton *>("replayLatest");
    auto *play=dialog.findChild<QPushButton *>("replayPlayPause");
    auto *speed=dialog.findChild<QComboBox *>("replayPlaySpeed");
    auto *condition=dialog.findChild<QPushButton *>("replayConditionCapture");
    CHECK(watch && watchSummary && watchSummary->text().contains("窗口 10000 ms") && watchSummary->text().contains("跟随当前记录") && watchCursor && watchCursor->text().contains("游标 A") && watchRange && watchRange->text().contains("区间统计将在") && watchVariables && watchVariables->text()=="变量 1/1" && watchVariables->menu() && watchFollow && watchFollow->isChecked() && points && timeline && sources && compare && latest && latest->isEnabled() && play && play->isEnabled() && speed && speed->count()==5 && speed->currentText()=="1×" && !compare->isEnabled() &&
          points->columnCount()==7 && points->rowCount()==0 && condition && condition->isEnabled());
    watchFollow->setChecked(false);
    app.processEvents();
    CHECK(!watchFollow->isChecked() && watchSummary->text().contains("视窗已锁定"));
    watchFollow->setChecked(true);
    app.processEvents();
    CHECK(watchSummary->text().contains("跟随当前记录"));
    const int startRow=table->currentRow();
    play->click();
    for (int i=0;i<20 && table->currentRow()<=startRow;++i) QTest::qWait(5);
    CHECK(table->currentRow()>startRow);
    CHECK(play->text()=="暂停");
    play->click();
    CHECK(play->text()=="播放");
    QAction *variableAction=nullptr;
    for (auto *action:watchVariables->menu()->actions())
        if (action->isCheckable()) { variableAction=action; break; }
    CHECK(variableAction);
    variableAction->setChecked(false);
    app.processEvents();
    CHECK(watchVariables->text()=="变量 0/1" && watchSummary->text().contains("变量 无"));
    variableAction->setChecked(true);
    app.processEvents();
    CHECK(watchVariables->text()=="变量 1/1");
    auto *chart=static_cast<WatchChart *>(dialog.findChild<QWidget *>("replayWatchChart"));
    CHECK(chart && chart->zoom);
    chart->zoom(-1);
    CHECK(watchSummary->text().contains("窗口 5000 ms"));
    dialog.show();
    app.processEvents();
    CHECK(details->toPlainText().contains("截至当前块"));
    table->selectRow(6);
    app.processEvents();
    CHECK(points->rowCount()==2);
    CHECK(QMetaObject::invokeMethod(points,"cellClicked",Qt::DirectConnection,
                                    Q_ARG(int,0),Q_ARG(int,2)));
    CHECK(points->rowCount()==1 && table->currentRow()==3 &&
          details->toPlainText().contains("序号   4"));
    latest->click();
    app.processEvents();
    CHECK(!latest->isEnabled());

    bool conditionPassed=false;
    QTimer::singleShot(0,[&] {
        auto *panel=dialog.findChild<QDialog *>("replayConditionDialog");
        if (!panel) return;
        auto *threshold=panel->findChild<QDoubleSpinBox *>();
        auto *run=panel->findChild<QPushButton *>(QString(),Qt::FindDirectChildrenOnly);
        if (threshold) threshold->setValue(10);
        for (auto *button:panel->findChildren<QPushButton *>())
            if (button->text()=="查找") run=button;
        if (run) run->click();
        auto *results=panel->findChild<QTableWidget *>("replayConditionResults");
        auto *summary=panel->findChild<QLabel *>("replayConditionSummary");
        conditionPassed=results && results->rowCount()==1 && summary && summary->text().contains("封存");
        panel->accept();
    });
    condition->click();
    CHECK(conditionPassed);
    return 0;
}
