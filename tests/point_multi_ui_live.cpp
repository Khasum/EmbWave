#include "debug_page.h"
#include "window.h"
#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QSettings>
#include <QSpinBox>
#include <QTableView>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QTreeWidget>
#include <array>

using namespace monitor;

// Use only a dedicated point-multi fixture on a pinned SSH endpoint.
// Do not persist credentials or take screenshots of the host.
#define CHECK(e) do { if (!(e)) { qCritical("Failure in %s, line %d",stage,__LINE__); return 1; } } while(false)

int main(int argc,char **argv) {
    if (!qEnvironmentVariableIsSet("EMBWAVE_MULTI_PID")) return 77;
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
    const int pid=qEnvironmentVariableIntValue("EMBWAVE_MULTI_PID");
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
    auto *map=page.findChild<QPushButton*>("sourceMapping");
    auto *code=page.findChild<QPlainTextEdit*>("sourceCode");
    CHECK(map && code);
    stage="source map";
    const auto root=qEnvironmentVariable("EMBWAVE_TEST_SOURCE");
    CHECK(!root.isEmpty());
    {
        CHECK(QTest::qWaitFor([&]{return map->isEnabled();},20000));
        auto *files=page.findChild<QTreeWidget*>("sourceFiles");
        CHECK(files);
        const auto rows=files->findItems("point_multi.cpp",Qt::MatchExactly|Qt::MatchRecursive);
        CHECK(rows.size()==1);
        files->setCurrentItem(rows.front());
        files->scrollToItem(rows.front());
        {
            bool applied=false;
            QTimer::singleShot(0,&page,[&]{
                auto *dialog=page.findChild<QDialog*>("sourceMappingDialog");
                if (!dialog) return;
                dialog->findChild<QComboBox*>("sourceMode")->setCurrentIndex(1);
                dialog->findChild<QLineEdit*>("sourceBuildRoot")->setText(root);
                dialog->findChild<QLineEdit*>("sourceLocalRoot")->setText(QDir::currentPath());
                dialog->findChild<QLineEdit*>("sourceRemoteRoot")->setText(root);
                auto *ok=dialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok);
                applied=ok->isEnabled();
                if (applied) ok->click();
                else dialog->reject();
            });
            map->click();
            CHECK(applied);
            CHECK(QTest::qWaitFor([&]{return code->toPlainText().contains("sent = frame_id;");},10000));
            CHECK(code->isReadOnly());
        }
    }

    auto button=[&](const char *name){return page.findChild<QPushButton*>(name);};
    auto *select=button("sourceSetPoint"),*copy=button("pointDuplicate"),*probe=button("pointProbe");
    auto *arm=button("pointArm"),*stop=button("pointDisarm"),*one=button("pointStopOne");
    auto *pause=button("pointPause"),*remove=button("pointRemove");
    auto *points=page.findChild<QTreeWidget*>("pointList");
    auto *threads=page.findChild<QComboBox*>("pointThread");
    auto *every=page.findChild<QSpinBox*>("pointEvery");
    auto *stats=page.findChild<QLabel*>("pointSummary");
    auto *budget=page.findChild<QLabel*>("pointBudget");
    auto *watch=page.findChild<QTreeWidget*>("pointLocals");
    auto *scope=page.findChild<QWidget*>("pointScope");
    auto *table=page.findChild<QTableView*>("pointTable");
    CHECK(select && copy && probe && arm && stop && one && pause && remove);
    CHECK(points && threads && every && stats && budget && watch && scope && table);

    const QStringList keys{"frame_id","residual","velocity"};
    const std::array<int,4> periods{1,1,2,10};
    std::array<int,4> tid{};
    auto item=[&](int i){return points->topLevelItem(i);};
    auto running=[&]{return budget->property("running").toInt();};
    auto received=[&](int i){return item(i)?item(i)->text(7).toULongLong():quint64(0);};
    auto viewed=[&]{return stats->property("received").toULongLong();};
    auto choose=[&](int i){
        if (!item(i)) return false;
        points->setCurrentItem(item(i));
        return QTest::qWaitFor([&]{
            return code->textCursor().blockNumber()+1==(i%2?34:26) && points->currentItem()==item(i);
        },3000);
    };
    auto find=[&](const QString &name){return threads->findText(name,Qt::MatchStartsWith);};

    stage="create four points";
    for (int i=0;i<4;++i) {
        if (i<2) {
            auto cursor=code->textCursor();
            const auto at=code->toPlainText().indexOf(i?"sent = frame_id;":"parsed = frame_id;");
            CHECK(at>=0);
            cursor.setPosition(at);
            code->setTextCursor(cursor);
            code->centerCursor();
            CHECK(QTest::qWaitFor([&]{return select->isEnabled();},3000));
            select->click();
        } else {
            CHECK(choose(i-2));
            CHECK(copy->isEnabled());
            copy->click();
        }
        CHECK(QTest::qWaitFor([&]{
            return points->topLevelItemCount()==i+1 && threads->isEnabled() && find("ew-parse")>=0 &&
                   find("ew-send")>=0 && watch->findItems("velocity",Qt::MatchExactly).size()==1;
        },20000));
        CHECK(points->currentItem()==item(i) && item(i)->checkState(0)==Qt::Checked);
        if (i>=2) {
            threads->setCurrentIndex(find("ew-parse"));
            CHECK(!arm->isEnabled()); // A second event at this PC on the same TID is redundant.
        }
        threads->setCurrentIndex(find(i<2?"ew-parse":"ew-send"));
        tid[i]=threads->currentData().toInt();
        every->setValue(periods[i]);
        for (const auto &key:keys) {
            auto rows=watch->findItems(key,Qt::MatchExactly);
            CHECK(rows.size()==1 && rows.front()->flags().testFlag(Qt::ItemIsUserCheckable));
            if (i<2) rows.front()->setCheckState(0,Qt::Checked);
            CHECK(rows.front()->checkState(0)==Qt::Checked);
        }
    }
    CHECK(points->isVisible() && tid[0]>0 && tid[2]>0 && tid[0]!=tid[2] && tid[0]==tid[1] && tid[2]==tid[3]);
    stage="slot budget";
    CHECK(choose(1));
    CHECK(budget->property("required").toInt()==2);
    item(0)->setCheckState(0,Qt::Unchecked);
    CHECK(budget->property("required").toInt()==1);
    item(0)->setCheckState(0,Qt::Checked);
    CHECK(budget->property("required").toInt()==2 && probe->isEnabled());
    probe->click();
    CHECK(QTest::qWaitFor([&]{return arm->isEnabled() && budget->property("available").toInt()>=2;},9000));
    qInfo("PASS four points, two TIDs, available slots %d",budget->property("available").toInt());

    auto confirm=[&](bool yes) {
        if (!arm->isEnabled()) return false;
        bool accepted=false;
        QTimer timer;
        timer.setSingleShot(true);
        QObject::connect(&timer,&QTimer::timeout,&page,[&]{
            auto *box=qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            if (!box) return;
            const auto body=box->text()+box->informativeText()+box->detailedText();
            if (box->objectName()!="pointConfirm" || !body.contains("point_multi.cpp:26")
                    || !body.contains("point_multi.cpp:34") || !body.contains("ew-parse")
                    || !body.contains("ew-send")) {box->reject();return;}
            auto *act=box->button(yes?QMessageBox::Yes:QMessageBox::Cancel);
            if (!act) {box->reject();return;}
            accepted=true;
            act->click();
        });
        timer.start(0);
        arm->click();
        return accepted;
    };
    stage="cancel and start group";
    CHECK(confirm(false) && !running() && !stop->isEnabled());
    CHECK(confirm(true));
    CHECK(QTest::qWaitFor([&]{return running()==4 && received(0)>=230 && received(1)>=230 &&
                                    received(2)>=6 && received(3)>=4;},10000));
    CHECK(!copy->isEnabled() && !threads->isEnabled() && !remove->isEnabled() && !select->isEnabled());
    auto verify=[&](int i){
        auto *m=table->model();
        if (m->columnCount()!=8 || m->rowCount()<3 || scope->property("channels").toInt()!=3 ||
            scope->property("ordinal").toULongLong()!=viewed() || !scope->isVisible()) return false;
        std::array<int,3> columns{};
        for (int j=0;j<3;++j) {
            int col=5;
            while (col<8 && m->headerData(col,Qt::Horizontal).toString()!=keys[j]) ++col;
            auto rows=watch->findItems(keys[j],Qt::MatchExactly);
            if (col>=8 || rows.size()!=1 || rows.front()->text(1)!=m->index(0,col).data().toString()) return false;
            columns[j]=col;
        }
        quint64 prior=0;
        for (int row=0;row<m->rowCount();++row) {
            const auto frame=m->index(row,columns[0]).data().toULongLong();
            const int expected=i%2 ? 127-int(frame&255):int(frame&255)-128;
            if (frame/1000000!=(i<2?1u:2u) || (row && prior-frame!=quint64(periods[i])) ||
                m->index(row,3).data().toInt()!=tid[i] ||
                m->index(row,columns[1]).data().toString()!=QString::number(expected) ||
                m->index(row,columns[2]).data().toString()!=QString::number(expected*0.25)) return false;
            prior=frame;
        }
        return true;
    };
    stage="per-point event, Watch and scope";
    for (int i:{0,2,3,1}) {
        CHECK(choose(i));
        CHECK(QTest::qWaitFor([&]{return verify(i);},2500));
    }
    const auto output=qEnvironmentVariable("EMBWAVE_TEST_SCREENSHOTS");
    if (!output.isEmpty()) {
        code->verticalScrollBar()->setValue(21);
        QTest::qWait(150);
        CHECK(QDir().mkpath(output));
        CHECK(page.grab().save(QDir(output).filePath("multi.png")));
    }
    stage="pause B independently";
    pause->click();
    const auto held=viewed(),a=received(0),d=received(3);
    CHECK(QTest::qWaitFor([&]{return received(1)>held && received(0)>a && received(3)>d;},3000));
    CHECK(viewed()==held && verify(1));
    pause->click();
    CHECK(QTest::qWaitFor([&]{return viewed()>held && verify(1);},3000));
    stage="release B only";
    CHECK(one->isEnabled());
    one->click();
    CHECK(QTest::qWaitFor([&]{return running()==3;},6000));
    const auto stopped=received(1),before=received(0);
    CHECK(QTest::qWaitFor([&]{return received(0)>before+25;},3000));
    CHECK(stopped==received(1) && stopped>=held);
    stage="stop all and reconcile";
    stop->click();
    CHECK(QTest::qWaitFor([&]{return !running() && arm->isEnabled();},8000));
    for (int i=0;i<4;++i) {
        CHECK(choose(i) && verify(i));
        const auto hits=stats->property("hits").toULongLong();
        CHECK(hits/periods[i]==viewed() && viewed()==received(i) && stats->property("lost").toULongLong()==0);
        CHECK(stats->property("filtered").toULongLong()+viewed()==hits);
        qInfo("PASS %c TID %d N=%d hits=%llu records=%llu",'A'+i,tid[i],periods[i],hits,viewed());
    }
    stage="restart a subset while viewing a disabled point";
    const auto retained=received(3);
    item(3)->setCheckState(0,Qt::Unchecked);
    CHECK(confirm(true));
    CHECK(QTest::qWaitFor([&]{return running()==3 && received(0)>20 && received(2)>=3;},8000));
    CHECK(points->currentItem()==item(0) && choose(3) && received(3)==retained && verify(3));
    CHECK(!one->isEnabled());
    stop->click();
    CHECK(QTest::qWaitFor([&]{return !running() && arm->isEnabled();},8000));
    auto *status=page.findChild<QLabel*>("pointStatus");
    const auto total=received(0)+received(1)+received(2);
    CHECK(status && status->text().contains(QString("实收 %1   ·").arg(total)) && received(3)==retained);
    qInfo("PASS subset restart, retained D, summary for A+B+C");
    item(3)->setCheckState(0,Qt::Checked);
    stage="reattach, disconnect and retain history";
    CHECK(confirm(true));
    CHECK(QTest::qWaitFor([&]{return running()==4 && received(0)>10 && received(3)>=3;},8000));
    session.stop();
    CHECK(QTest::qWaitFor([&]{return !running() && !arm->isEnabled() && !session.device().online;},15000));
    for (int i=0;i<4;++i) CHECK(choose(i) && verify(i));
    qInfo("PASS multipoint snapshots, pause, partial disarm, rearm and frozen disconnect review");
    return 0;
}
