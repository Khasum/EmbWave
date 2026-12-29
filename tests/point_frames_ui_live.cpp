#include "debug_page.h"
#include "window.h"
#include <QApplication>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QTableView>
#include <QTableWidget>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QTreeWidget>
#include <array>
#include <cstdio>

using namespace monitor;

// Run against the dedicated point-frames sample with an explicitly pinned host.
#define CHECK(e) do { if (!(e)) { std::fprintf(stderr,"Failure in %s, line %d\n",stage,__LINE__); qCritical("Failure in %s, line %d",stage,__LINE__); return 1; } } while(false)

namespace {
template<class Fn>
bool modal(QPushButton *button, const QString &name, Fn interact) {
    if (!button || !button->isEnabled()) return false;
    bool accepted=false;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(&timer,&QTimer::timeout,[&]{
        auto *dialog=qobject_cast<QDialog*>(QApplication::activeModalWidget());
        if (!dialog) return;
        if (dialog->objectName()==name) accepted=interact(dialog);
        if (!accepted) dialog->reject();
    });
    timer.start(0);
    button->click();
    return accepted;
}

bool clickRow(QTreeWidget *list,int i) {
    auto *item=list->topLevelItem(i);
    if (!item || !list->isVisible()) return false;
    list->scrollToItem(item);
    auto rect=list->visualItemRect(item).intersected(list->viewport()->rect());
    if (rect.isEmpty()) return false;
    QTest::mouseClick(list->viewport(),Qt::LeftButton,Qt::NoModifier,QPoint(30,rect.center().y()));
    return true;
}
} // namespace

int main(int argc,char **argv) {
    if (!qEnvironmentVariableIsSet("EMBWAVE_FRAMES_PID")) return 77;
    const char *stage="fixture";
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc,argv);
    app.setQuitOnLastWindowClosed(false);
    QTemporaryDir temp;
    CHECK(temp.isValid());
    for (auto scope:{QSettings::UserScope,QSettings::SystemScope})
        QSettings::setPath(QSettings::IniFormat,scope,temp.path());
    Profile config;
    config.host=qEnvironmentVariable("EMBWAVE_A_HOST","127.0.0.1");
    config.user=qEnvironmentVariable("EMBWAVE_A_USER");
    config.alias="Lab";
    config.reconnect=false;
    config.port=qEnvironmentVariable("EMBWAVE_A_PORT").toUShort();
    config.privateKey=qEnvironmentVariable("EMBWAVE_FLEET_KEY");
    const auto pin=qEnvironmentVariable("EMBWAVE_A_FINGERPRINT");
    const int pid=qEnvironmentVariableIntValue("EMBWAVE_FRAMES_PID");
    CHECK(pin.startsWith("SHA256:") && pin.size()==50 && config.port && pid>0 && !config.user.isEmpty());
    Window window;
    Session session(config);
    DebugPage page;
    page.resize(1740,1110);
    page.show();
    session.start(qgetenv("EMBWAVE_TEST_PASSWORD"),pin);
    stage="connect";
    Process process{};
    CHECK(QTest::qWaitFor([&]{
        if (session.device().online)
            for (const auto &p:session.device().processes)
                if (p.pid==pid && !p.exited) {process=p;return true;}
        return false;
    },30000));
    page.open(&session,process);
    auto button=[&](const char *name){return page.findChild<QPushButton*>(name);};
    auto tree=[&](const char *name){return page.findChild<QTreeWidget*>(name);};
    auto *map=button("sourceMapping");
    auto *code=page.findChild<QPlainTextEdit*>("sourceCode");
    const auto root=qEnvironmentVariable("EMBWAVE_TEST_SOURCE");
    stage="source mapping";
    CHECK(map && code && !root.isEmpty());
    CHECK(QTest::qWaitFor([&]{return map->isEnabled();},20000));
    auto *files=tree("sourceFiles");
    CHECK(files);
    const auto sources=files->findItems("point_frames.cpp",Qt::MatchExactly|Qt::MatchRecursive);
    CHECK(sources.size()==1);
    files->setCurrentItem(sources.first());
    CHECK(modal(map,"sourceMappingDialog",[&](QDialog *dialog){
        dialog->findChild<QComboBox*>("sourceMode")->setCurrentIndex(1);
        dialog->findChild<QLineEdit*>("sourceBuildRoot")->setText(root);
        dialog->findChild<QLineEdit*>("sourceLocalRoot")->setText(QDir::currentPath());
        dialog->findChild<QLineEdit*>("sourceRemoteRoot")->setText(root);
        auto *ok=dialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok);
        if (!ok || !ok->isEnabled()) return false;
        ok->click();
        return true;
    }));
    CHECK(QTest::qWaitFor([&]{return code->toPlainText().contains("sent = frame_id;");},10000));

    stage="four sites on three threads";
    auto *select=button("sourceSetPoint"),*arm=button("pointArm"),*stop=button("pointDisarm");
    auto *one=button("pointStopOne"),*configure=button("frameConfigure");
    auto *points=tree("pointList"),*watch=tree("pointLocals");
    auto *threads=page.findChild<QComboBox*>("pointThread");
    auto *budget=page.findChild<QLabel*>("pointBudget");
    CHECK(select && arm && stop && one && configure && points && watch && threads && budget);
    auto running=[&]{return budget->property("running").toInt();};
    auto received=[&](int i){return points->topLevelItem(i)->text(7).toULongLong();};
    const QStringList names{"received","parsed","processed","sent"};
    const QStringList workers{"ew-recv","ew-recv","ew-algo","ew-send"};
    std::array<int,4> lines{},tids{};
    for (int i=0;i<4;++i) {
        auto cursor=code->textCursor();
        const auto at=code->toPlainText().indexOf(names[i]+" = frame_id;");
        CHECK(at>=0);
        cursor.setPosition(at);
        lines[i]=cursor.blockNumber()+1;
        code->setTextCursor(cursor);
        code->centerCursor();
        CHECK(QTest::qWaitFor([&]{return select->isEnabled();},3000));
        select->click();
        auto thread=[&]{return threads->findText(workers[i],Qt::MatchStartsWith);};
        CHECK(QTest::qWaitFor([&]{
            return points->topLevelItemCount()==i+1 && threads->isEnabled() && thread()>=0;
        },20000));
        threads->setCurrentIndex(thread());
        tids[i]=threads->currentData().toInt();
        QStringList fields{"frame_id","point_count"};
        if (i==2) fields<<"process_time"<<"target_speed";
        for (const auto &name:fields) {
            auto rows=watch->findItems(name,Qt::MatchExactly);
            CHECK(rows.size()==1 && rows.front()->flags().testFlag(Qt::ItemIsUserCheckable));
            rows.front()->setCheckState(0,Qt::Checked);
            CHECK(rows.front()->checkState(0)==Qt::Checked);
        }
    }
    CHECK(tids[0]==tids[1] && tids[1]!=tids[2] && tids[1]!=tids[3] && tids[2]!=tids[3]);

    stage="configure frame_id";
    CHECK(modal(configure,"framePlan",[](QDialog *dialog){
        for (const auto tag:QString("ABCD")) {
            auto *key=dialog->findChild<QComboBox*>("frameKey_"+QString(tag));
            auto *qualifier=dialog->findChild<QComboBox*>("frameQualifier_"+QString(tag));
            if (!key || key->currentText()!="frame_id" || !qualifier || qualifier->currentIndex()!=0)
                return false;
        }
        auto *box=dialog->findChild<QDialogButtonBox*>();
        auto *ok=box?box->button(QDialogButtonBox::Ok):nullptr;
        if (!ok || !ok->isEnabled()) return false;
        ok->click();
        return true;
    }));
    auto start=[&]{
        return modal(arm,"pointConfirm",[&](QDialog *dialog){
            auto *box=qobject_cast<QMessageBox*>(dialog);
            if (!box) return false;
            const auto body=box->text()+box->informativeText()+box->detailedText();
            for (int i=0;i<4;++i)
                if (!body.contains(QString("point_frames.cpp:%1").arg(lines[i])) || !body.contains(workers[i]))
                    return false;
            if (!body.contains("frame_id")) return false;
            box->button(QMessageBox::Yes)->click();
            return true;
        });
    };
    stage="start and await complete frames";
    CHECK(start());
    auto *list=tree("frameList"),*stages=tree("frameStages");
    auto *total=page.findChild<QLabel*>("frameTotal");
    auto *scope=page.findChild<QWidget*>("pointScope");
    auto *events=page.findChild<QTableView*>("pointTable");
    auto *prev=button("framePrev"),*next=button("frameNext"),*follow=button("frameFollow");
    auto *timelineMode=button("frameTimelineMode");
    auto *trackMode=button("frameTrackMode");
    CHECK(list && stages && total && scope && events && prev && next && follow && timelineMode && trackMode);
    auto completeRow=[&](){
        if (running()!=4 || !list->isVisible()) return -1;
        for (int row=7;row+1<list->topLevelItemCount();++row) {
            bool complete=true;
            for (int j=row-1;j<=row+1;++j)
                if (list->topLevelItem(j)->text(1)!="完整") complete=false;
            if (complete) return row;
        }
        return -1;
    };
    CHECK(QTest::qWaitFor([&]{return completeRow()>=0;},15000));
    stage="render continuous timeline";
    timelineMode->click();
    CHECK(timelineMode->isChecked() && timelineMode->text()=="单帧阶段图");
    CHECK(!trackMode->isEnabled() && !trackMode->isChecked());
    QTest::qWait(120);
    timelineMode->click();
    CHECK(!timelineMode->isChecked() && timelineMode->text()=="连续时间线");
    CHECK(trackMode->isEnabled());
    trackMode->click();
    CHECK(trackMode->isChecked());
    trackMode->click();
    CHECK(!trackMode->isChecked());
    auto rowAt=[&](int i){return stages->topLevelItem(i);};
    auto stamp=[&](int i){return rowAt(i)->data(0,Qt::UserRole).toULongLong();};
    auto reading=[&](const QString &name){
        auto rows=watch->findItems(name,Qt::MatchExactly);
        return rows.size()==1?rows.front()->text(1):QString();
    };
    auto value=[&](const QString &name){return reading(name).toULongLong();};
    auto linked=[&](int i,quint64 id){
        if (stages->topLevelItemCount()!=4 || code->textCursor().blockNumber()+1!=lines[i] ||
            threads->currentData().toInt()!=tids[i] || value("frame_id")!=id ||
            value("point_count")!=2048+id%23) return false;
        if (i==2) {
            bool ok=false;
            const double speed=reading("target_speed").toDouble(&ok);
            if (!ok || speed!=double(id&63)*0.25 || value("process_time")!=60+id%40) return false;
        }
        const auto ordinal=rowAt(i)->text(5).remove('#').toULongLong();
        auto *m=events->model();
        const auto row=events->currentIndex().row();
        return ordinal && ordinal==scope->property("ordinal").toULongLong() && row>=0 &&
               m->index(row,0).data().toULongLong()==ordinal && m->index(row,3).data().toInt()==tids[i] &&
               m->index(row,0).data(Qt::ToolTipRole).toString().contains(QString::number(stamp(i))+" ns");
    };
    auto selectComplete=[&](){
        const int row=completeRow();
        if (row<0 || !clickRow(list,row) || !list->currentItem()) return quint64(0);
        return list->currentItem()->text(0).toULongLong();
    };
    stage="reconcile all four events, source, scope and Watch";
    const auto id=selectComplete();
    CHECK(id>=18425 && stages->topLevelItemCount()==4);
    auto *compare=button("frameCompare");
    CHECK(compare && compare->isEnabled());
    stage="compare from thread timeline";
    trackMode->click();
    CHECK(trackMode->isChecked());
    CHECK(modal(compare,"frameCompareDialog",[](QDialog *dialog){
        auto *first=dialog->findChild<QComboBox*>("frameCompareFirst");
        auto *second=dialog->findChild<QComboBox*>("frameCompareSecond");
        auto *zero=dialog->findChild<QComboBox*>("frameCompareZero");
        auto *table=dialog->findChild<QTableWidget*>("frameCompareTable");
        auto *box=dialog->findChild<QDialogButtonBox*>();
        auto *close=box?box->button(QDialogButtonBox::Close):nullptr;
        if (!first || !second || !zero || !table || !close || first->count()<2 ||
            second->count()<2 || zero->count()<1 || table->rowCount()<5)
            return false;
        close->click();
        return true;
    }));
    CHECK(trackMode->isChecked());
    trackMode->click();
    CHECK(!trackMode->isChecked());
    quint64 sum=0;
    for (int i=0;i<4;++i) {
        CHECK(clickRow(stages,i));
        CHECK(QTest::qWaitFor([&]{return linked(i,id);},2500));
        auto *row=rowAt(i);
        CHECK(row->text(0)==QString(QChar('A'+i)) && row->text(2).contains(workers[i]));
        CHECK(stamp(i)>0 && row->data(3,Qt::UserRole).isValid());
        CHECK(row->data(3,Qt::UserRole).toULongLong()==stamp(i)-stamp(0));
        if (i) {
            const auto elapsed=row->data(4,Qt::UserRole).toULongLong();
            CHECK(stamp(i)>stamp(i-1) && elapsed==stamp(i)-stamp(i-1));
            sum+=elapsed;
        }
    }
    CHECK(total->property("ns").toULongLong()==sum && sum==stamp(3)-stamp(0));
    qInfo("PASS frame %llu: %llu + %llu + %llu = %llu ns, exact events on three TIDs",
          id,stamp(1)-stamp(0),stamp(2)-stamp(1),stamp(3)-stamp(2),sum);

    stage="navigate by frame while retaining point C";
    CHECK(clickRow(stages,2) && QTest::qWaitFor([&]{return linked(2,id);},2000));
    const auto before=received(2);
    CHECK(QTest::qWaitFor([&]{return received(2)>before+8;},4000));
    CHECK(linked(2,id) && prev->isEnabled());
    prev->click();
    CHECK(QTest::qWaitFor([&]{return linked(2,id-1);},2000));
    CHECK(next->isEnabled());
    next->click();
    CHECK(QTest::qWaitFor([&]{return linked(2,id);},2000));
    const auto output=qEnvironmentVariable("EMBWAVE_TEST_SCREENSHOTS");
    if (!output.isEmpty()) {
        QTest::qWait(120);
        CHECK(QDir().mkpath(output) && page.grab().save(QDir(output).filePath("frames.png")));
    }
    qInfo("PASS previous/next frame, historical hit linked during ongoing capture");

    stage="back from an exact event to the corresponding frame";
    auto *tabs=page.findChild<QWidget*>("frameTimeline");
    CHECK(tabs);
    while (tabs && !qobject_cast<QTabWidget*>(tabs)) tabs=tabs->parentWidget();
    auto *lower=qobject_cast<QTabWidget*>(tabs);
    CHECK(lower && lower->count()>=3);
    lower->setCurrentIndex(1);
    auto *locate=button("frameLocate");
    CHECK(locate && locate->isVisible() && locate->isEnabled());
    auto *model=events->model();
    CHECK(model->rowCount()>=4);
    events->scrollToTop();
    const auto picked=model->index(3,5).data().toULongLong();
    CHECK(picked && picked!=id);
    QTest::mouseClick(events->viewport(),Qt::LeftButton,Qt::NoModifier,
                      events->visualRect(model->index(3,0)).center());
    locate->click();
    CHECK(QTest::qWaitFor([&]{
        return list->isVisible() && list->currentItem() &&
               list->currentItem()->text(0).toULongLong()==picked && linked(2,picked);
    },2000));
    qInfo("PASS reverse lookup from an event row to frame %llu",picked);

    stage="unload C, stop group and inspect missing point";
    CHECK(follow->isEnabled());
    follow->click();
    CHECK(QTest::qWaitFor([&]{return value("frame_id")>id;},3000));
    CHECK(threads->currentData().toInt()==tids[2] && one->isEnabled());
    one->click();
    CHECK(QTest::qWaitFor([&]{return running()==3;},6000));
    const auto fixed=received(2),sent=received(3);
    CHECK(QTest::qWaitFor([&]{return received(3)>sent+18;},4000));
    CHECK(received(2)==fixed && stop->isEnabled());
    stop->click();
    auto missingRow=[&](){
        if (running() || !arm->isEnabled()) return -1;
        for (int row=2;row<list->topLevelItemCount();++row)
            if (list->topLevelItem(row)->text(1).contains("缺")) return row;
        return -1;
    };
    CHECK(QTest::qWaitFor([&]{return missingRow()>=0;},8000));
    CHECK(clickRow(list,missingRow()) && list->currentItem() && stages->topLevelItemCount()==4);
    const auto incomplete=list->currentItem()->text(0).toULongLong();
    CHECK(incomplete>id && stamp(0) && stamp(1)>stamp(0) && !stamp(2) && stamp(3)>stamp(1));
    CHECK(rowAt(1)->data(4,Qt::UserRole).toULongLong()==stamp(1)-stamp(0));
    CHECK(!rowAt(2)->data(4,Qt::UserRole).isValid() && !rowAt(3)->data(4,Qt::UserRole).isValid());
    CHECK(total->property("ns").toULongLong()==stamp(3)-stamp(0));
    CHECK(clickRow(stages,2));
    CHECK(QTest::qWaitFor([&]{return !value("frame_id") && !scope->property("ordinal").toULongLong();},2000));
    if (!output.isEmpty()) {
        QTest::qWait(120);
        CHECK(page.grab().save(QDir(output).filePath("missing.png")));
    }
    CHECK(clickRow(stages,3));
    CHECK(QTest::qWaitFor([&]{return linked(3,incomplete);},2000));
    qInfo("PASS missing C for frame %llu: A-B and A-D retained without stale C",incomplete);

    stage="repeated business key and ambiguous candidates";
    auto chooseKey=[&](const QString &field) {
        return modal(configure,"framePlan",[&](QDialog *dialog){
            for (const auto tag:QString("ABCD")) {
                auto *combo=dialog->findChild<QComboBox*>("frameKey_"+QString(tag));
                if (!combo || combo->findText(field)<0) return false;
                combo->setCurrentText(field);
            }
            auto *ok=dialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok);
            if (!ok->isEnabled()) return false;
            ok->click();
            return true;
        });
    };
    CHECK(chooseKey("point_count") && start());
    CHECK(QTest::qWaitFor([&]{return running()==4 && received(3)>60;},10000));
    stop->click();
    CHECK(QTest::qWaitFor([&]{return !running() && arm->isEnabled();},8000));
    CHECK(list->topLevelItemCount()==23 && list->topLevelItem(0)->text(1).contains("歧义"));
    CHECK(clickRow(list,0) && clickRow(stages,2));
    CHECK(!total->property("ns").isValid() && !value("frame_id"));
    auto *candidates=page.findChild<QComboBox*>("frameCandidates");
    CHECK(candidates && candidates->isVisible() && candidates->count()>=3);
    CHECK(QMetaObject::invokeMethod(candidates,"activated",Q_ARG(int,1)));
    const auto first=value("frame_id");
    CHECK(first>incomplete);
    CHECK(QMetaObject::invokeMethod(candidates,"activated",Q_ARG(int,2)));
    CHECK(value("frame_id")==first+23 && !total->property("ns").isValid());
    qInfo("PASS repeated key, no inferred latency, checked both candidate snapshots");
    stage="restart and retain selected history across disconnect";
    CHECK(chooseKey("frame_id"));
    CHECK(start());
    CHECK(QTest::qWaitFor([&]{return completeRow()>=0;},15000));
    const auto renewed=selectComplete();
    CHECK(renewed>incomplete && clickRow(stages,2));
    CHECK(QTest::qWaitFor([&]{return linked(2,renewed);},2000));
    session.stop();
    CHECK(QTest::qWaitFor([&]{return !running() && !arm->isEnabled() && !session.device().online;},15000));
    CHECK(linked(2,renewed));
    CHECK(clickRow(stages,0));
    CHECK(QTest::qWaitFor([&]{return linked(0,renewed);},2000));
    qInfo("PASS fresh frame session and disconnected history");
    return 0;
}
