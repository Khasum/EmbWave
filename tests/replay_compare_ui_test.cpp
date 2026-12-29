#include "frame_compare_panel.h"
#include "recording.h"
#include "replay_decoder.h"
#include "replay_dialog.h"
#include "replay_source.h"

#include <QApplication>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTest>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTimer>
#include <QTabWidget>
#include <cstdio>

using namespace monitor;

#define CHECK(x) do { \
    if (!(x)) { std::fprintf(stderr,"replay compare UI assertion at %d: %s\n",__LINE__,#x); return 1; } \
} while (false)

static QByteArray json(const QJsonObject &object) {
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

static QJsonObject locals(quint64 offset) {
    return QJsonObject{{"type","locals"},{"buildId","build1"},
                       {"offset",QString::number(offset)},
                       {"fields",QJsonArray{
                           QJsonObject{{"id",0},{"name","frame_id"},{"type","uint64"},
                                        {"location","stack+0"},{"reason",""},
                                        {"kind","u"},{"bytes",8}}}},
                       {"note",""}};
}

static QJsonObject events(const QString &tag,const QJsonArray &rows) {
    return QJsonObject{{"type","events"},{"tag",tag},{"hits","2"},
                       {"lost","0"},{"throttle","0"},{"events",rows}};
}

int main(int argc,char **argv) {
    QApplication app(argc,argv);
    QTemporaryDir dir;
    CHECK(dir.isValid());
    const auto rxPath=dir.filePath("rx.cpp");
    const auto algPath=dir.filePath("alg.cpp");
    {
        QFile rx(rxPath);
        CHECK(rx.open(QIODevice::WriteOnly|QIODevice::Text));
        CHECK(rx.write("int rx() { return 42; }\n")>0);
        QFile alg(algPath);
        CHECK(alg.open(QIODevice::WriteOnly|QIODevice::Text));
        CHECK(alg.write("int alg() { return 43; }\n")>0);
    }
    const auto path=dir.filePath("compare.ewr");
    QString error;
    RecordingWriter writer;
    CHECK(writer.open(path,QJsonObject{{"arch","x86_64"}},error));
    const QJsonObject pointConfig{{"type","point-config"},{"buildId","build1"},
        {"command","GROUP build1 A:1:123:16:1:0 B:2:124:20:1:0"},
        {"sites",QJsonArray{
            QJsonObject{{"tag","A"},{"path",rxPath},{"line",1},{"instruction","ldr"}},
            QJsonObject{{"tag","B"},{"path",algPath},{"line",1},{"instruction","bl"}}}}};
    const QJsonObject frameConfig{{"type","frame-config"},{"version",1},
        {"buildId","build1"},{"lanes",QJsonArray{
            QJsonObject{{"tag","A"},{"keyId",0},{"qualifierId",-1}},
            QJsonObject{{"tag","B"},{"keyId",0},{"qualifierId",-1}}}}};
    CHECK(writer.append(RecordingKind::Config,1,0,json(pointConfig),error));
    CHECK(writer.append(RecordingKind::PointJson,2,0,json(locals(16)),error));
    CHECK(writer.append(RecordingKind::PointJson,3,0,json(locals(20)),error));
    CHECK(writer.append(RecordingKind::Config,4,0,json(frameConfig),error));
    CHECK(writer.append(RecordingKind::PointJson,5,100,json(events("A",QJsonArray{
        QJsonArray{QStringLiteral("100"),1,QJsonArray{"42"}},
        QJsonArray{QStringLiteral("200"),1,QJsonArray{"43"}}})),error));
    CHECK(writer.append(RecordingKind::PointJson,6,110,json(events("B",QJsonArray{
        QJsonArray{QStringLiteral("110"),2,QJsonArray{"42"}},
        QJsonArray{QStringLiteral("220"),2,QJsonArray{"43"}}})),error));
    CHECK(writer.close(error));

    ReplaySource source;
    CHECK(source.open(path,error));
    ReplayDecoder decoder;
    decoder.decode(source);
    const auto rows=decoder.frames().window();
    CHECK(rows.size()==2);
    FrameCompareDialog dialog(nullptr,decoder.pointGroup(),rows,decoder.frameTags());
    auto *table=dialog.findChild<QTableWidget *>("frameCompareTable");
    CHECK(table && table->rowCount()==5);
    bool sawStage=false,sawVariable=false,sawEndToEnd=false;
    for (int i=0;i<table->rowCount();++i) {
        const auto text=table->item(i,0)->text();
        sawStage|=text=="B";
        sawVariable|=text=="A.frame_id";
        sawEndToEnd|=text.startsWith("端到端") && table->item(i,3)->text().startsWith("+");
    }
    CHECK(sawStage && sawVariable && sawEndToEnd);
    ReplayDialog replay(path);
    auto *button=replay.findChild<QPushButton *>("replayFrameCompare");
    auto *batch=replay.findChild<QPushButton *>("replayBatchAnalysis");
    auto *sources=replay.findChild<QTableWidget *>("replaySourceTable");
    CHECK(button && button->isEnabled() && batch && batch->isEnabled() && sources && sources->rowCount()==2 &&
          sources->item(0,1)->text()==rxPath &&
          sources->item(0,4)->text()=="本机可用");
    bool batchPassed=false;
    QTimer::singleShot(0,[&] {
        auto *panel=replay.findChild<QDialog *>("batchAnalysisDialog");
        auto *analysis=panel?panel->findChild<QTableWidget *>("batchAnalysisTable"):nullptr;
        auto *summary=panel?panel->findChild<QLabel *>("batchAnalysisSummary"):nullptr;
        batchPassed=panel && analysis && analysis->rowCount()==2 && summary && summary->text().contains("端到端");
        if (panel) panel->accept();
    });
    batch->click();
    CHECK(batchPassed);
    replay.show();
    app.processEvents();
    if (auto *tabs=replay.findChild<QTabWidget *>()) tabs->setCurrentIndex(3);
    app.processEvents();
    bool previewOk=false;
    QTimer::singleShot(0,[&] {
        auto *modal=QApplication::activeModalWidget();
        auto *preview=qobject_cast<QDialog *>(modal);
        auto *editor=preview?preview->findChild<QPlainTextEdit *>():nullptr;
        previewOk=preview && editor && editor->toPlainText().contains("int rx()") &&
            editor->textCursor().blockNumber()==0 && preview->windowTitle().contains(":1");
        if (preview) preview->close();
    });
    CHECK(QMetaObject::invokeMethod(sources,"cellDoubleClicked",Qt::DirectConnection,
                                    Q_ARG(int,0),Q_ARG(int,0)));
    CHECK(previewOk);
    return 0;
}
