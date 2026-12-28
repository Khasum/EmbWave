#include "debug_page.h"
#include "window.h"
#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QTableView>
#include <QTabWidget>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QTest>
#include <QTreeWidget>

using namespace monitor;

// The harness launches point-pipeline (metadata) or point-locals (snapshots).
// Do not persist credentials or take screenshots of the host.
#define CHECK(e) do { if (!(e)) { qCritical("Failure in %s, line %d",stage,__LINE__); return 1; } } while(false)

int main(int argc,char **argv) {
    if (!qEnvironmentVariableIsSet("EMBWAVE_POINT_PID")) return 77;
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
    const int pid=qEnvironmentVariableIntValue("EMBWAVE_POINT_PID");
    CHECK(pin.startsWith("SHA256:") && pin.size()==50 && config.port && pid>0 && !config.user.isEmpty());
    Window window;
    Session session(config);
    DebugPage page;
    const bool snapshot=qEnvironmentVariableIsSet("EMBWAVE_POINT_LOCALS");
    page.resize(snapshot?1710:1510,snapshot?1030:910);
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
    CHECK(!root.isEmpty()); {
        CHECK(QTest::qWaitFor([&]{return map->isEnabled();},20000));
        auto *files=page.findChild<QTreeWidget*>("sourceFiles");
        CHECK(files);
        const auto rows=files->findItems(snapshot?"point_locals.cpp":"point_pipeline.cpp",Qt::MatchExactly|Qt::MatchRecursive);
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
            if (!QTest::qWaitFor([&]{return code->toPlainText().contains("counter = frame_id;");},10000)) {
                for(auto *s:page.findChildren<QLabel*>())
                    if(s->objectName().startsWith("source")) qWarning()<<s->objectName()<<s->text().left(170);
                CHECK(false);
            }
            CHECK(code->isReadOnly());
        }
        auto cursor=code->textCursor();
        cursor.setPosition(code->toPlainText().indexOf("counter = frame_id;"));
        code->setTextCursor(cursor);
        code->centerCursor();
        qInfo("PASS SSH source");
    }
    stage="select point";
    auto *select=page.findChild<QPushButton*>("sourceSetPoint");
    auto *threads=page.findChild<QComboBox*>("pointThread");
    auto *arm=page.findChild<QPushButton*>("pointArm");
    auto *unload=page.findChild<QPushButton*>("pointDisarm");
    auto *pause=page.findChild<QPushButton*>("pointPause");
    auto *remove=page.findChild<QPushButton*>("pointRemove");
    auto *every=page.findChild<QSpinBox*>("pointEvery");
    auto *stats=page.findChild<QLabel*>("pointSummary");
    auto *table=page.findChild<QTableView*>("pointTable");
    CHECK(select && threads && arm && unload && pause && remove && every && stats && table);
    CHECK(QTest::qWaitFor([&]{return select->isEnabled();},3000));
    select->click();
    auto find=[&](const QString &name){return threads->findText(name,Qt::MatchStartsWith);};
    CHECK(QTest::qWaitFor([&]{return threads->isEnabled() && find("ew-parse")>=0 && find("ew-send")>=0;},20000));
    CHECK(threads->isVisible() && table->isVisible());
    auto *watch=page.findChild<QTreeWidget*>("pointLocals");
    auto *scope=page.findChild<QWidget*>("pointScope");
    auto *cursor=page.findChild<QLabel*>("pointCursor");
    const QStringList keys{"frame_id","residual","velocity"};
    auto *budget=page.findChild<QLabel*>("pointBudget");
    CHECK(budget);
    if (snapshot) {
        stage="DWARF catalog";
        CHECK(watch && watch->isVisible() && scope && cursor);
        for (const auto &key:keys) {
            auto entries=watch->findItems(key,Qt::MatchExactly);
            CHECK(entries.size()==1);
            auto *field=entries.front();
            CHECK(field->flags().testFlag(Qt::ItemIsUserCheckable));
            field->setCheckState(0,Qt::Checked);
        }
        auto unavailable=watch->findItems("echoes",Qt::MatchExactly);
        CHECK(unavailable.size()==1 && !unavailable.front()->text(3).isEmpty() &&
              !unavailable.front()->flags().testFlag(Qt::ItemIsUserCheckable));
    }
    auto count=[&](const char *prop="received"){return stats->property(prop).toULongLong();};
    auto confirm=[&](bool yes){
        if (!arm->isEnabled()) return false;
        bool clicked=false;
        QTimer::singleShot(0,&page,[&]{
            auto *box=qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            if (!box) return;
            if(box->objectName()!="pointConfirm" || !box->text().contains(snapshot?"point_locals.cpp:28":"point_pipeline.cpp:18")
                    || !box->text().contains(threads->currentText())) {box->reject();return;}
            clicked=true;
            box->button(yes?QMessageBox::Yes:QMessageBox::Cancel)->click();
        });
        arm->click();
        return clicked;
    };
    for(int n:{1,10}) {
        stage="confirm and sample";
        threads->setCurrentIndex(find(n==1?"ew-parse":"ew-send"));
        auto tid=threads->currentData().toInt();
        CHECK(tid>0 && arm->isEnabled());
        every->setValue(n);
        CHECK(confirm(false) && !unload->isEnabled());
        CHECK(confirm(true));
        CHECK(QTest::qWaitFor([&]{return budget->property("running").toInt()==1 && count()>=(n==1?230:4);},9000));
        CHECK(!select->isEnabled() && !threads->isEnabled() && !remove->isEnabled());
        CHECK(!page.findChild<QComboBox*>("debugTarget")->isEnabled());
        CHECK(table->model()->index(0,3).data().toInt()==tid);
        CHECK(table->model()->index(0,2).data().toDouble()>0);
        if (snapshot) {
            stage="linked snapshots";
            CHECK(scope->isVisible() && scope->property("channels").toInt()==3);
            auto *m=table->model();
            CHECK(m->columnCount()==8);
            const auto matches=[&](int row) {
                const auto ordinal=m->index(row,0).data().toULongLong();
                if (!ordinal || cursor->property("ordinal").toULongLong()!=ordinal ||
                    scope->property("ordinal").toULongLong()!=ordinal) return false;
                QStringList values;
                for (int i=0;i<3;++i) {
                    const auto rows=watch->findItems(keys[i],Qt::MatchExactly);
                    if (rows.size()!=1) return false;
                    values.append(rows.front()->text(1));
                    if (values.back()!=m->index(row,5+i).data().toString()) return false;
                }
                const auto id=values[0].toULongLong();
                const int expected=int(id&255)-128;
                return id>(1ULL<<53) && values[1]==QString::number(expected) &&
                       values[2].toDouble()==expected*0.25;
            };
            CHECK(matches(0));
            QTest::mouseClick(table->viewport(),Qt::LeftButton,Qt::NoModifier,
                              table->visualRect(m->index(3,0)).center());
            CHECK(pause->isChecked() && matches(3));
            CHECK(m->index(0,5).data().toULongLong()-m->index(3,5).data().toULongLong()==quint64(3*n));
            const auto last=count();
            QTest::qWait(230);
            CHECK(count()==last && matches(3));
            if (n==1) {
                QTest::mouseClick(scope,Qt::LeftButton,Qt::NoModifier,scope->rect().center());
                CHECK(table->currentIndex().row()>3 && matches(table->currentIndex().row()));
                QTest::mouseClick(scope,Qt::RightButton,Qt::NoModifier,QPoint(scope->width()*3/4,scope->height()/2));
                CHECK(cursor->text().contains("Δt") && matches(table->currentIndex().row()));
                const auto path=qEnvironmentVariable("EMBWAVE_TEST_SCREENSHOTS");
                if (!path.isEmpty()) {
                    CHECK(QDir().mkpath(path));
                    QTest::qWait(90);
                    CHECK(page.grab().save(QDir(path).filePath("snapshot.png")));
                }
            }
            pause->click();
            CHECK(QTest::qWaitFor([&]{return count()>last && matches(0);},3000));
            qInfo("PASS local values, u64, event selection, Watch and scope");
        }
        stage="pause / resume";
        pause->click();
        const auto held=count();
        QTest::qWait(400);
        CHECK(held==count());
        pause->click();
        CHECK(QTest::qWaitFor([&]{return count()>held;},4000));
        const auto output=qEnvironmentVariable("EMBWAVE_TEST_SCREENSHOTS");
        if (n==1 && !output.isEmpty()) {
            CHECK(QDir().mkpath(output));
            CHECK(page.grab().save(QDir(output).filePath(snapshot?"live.png":"point.png")));
        }
        stage="disarm and reconcile";
        unload->click();
        CHECK(QTest::qWaitFor([&]{return arm->isEnabled();},7000));
        CHECK(page.findChild<QComboBox*>("debugTarget")->isEnabled());
        CHECK(count("lost")==0 && count("hits")/n==count() && count("filtered")+count()==count("hits"));
        qInfo("PASS every %d: %llu hits / %llu received",n,count("hits"),count());
        const auto end=count();
        if (snapshot) {
            CHECK(end>=4);
            auto *m=table->model();
            for (int row=0;row<m->rowCount();++row) {
                auto id=m->index(row,5).data().toULongLong();
                const int expected=int(id&255)-128;
                CHECK(id>(1ULL<<53) && m->index(row,6).data().toString()==QString::number(expected));
                CHECK(m->index(row,7).data().toDouble()==expected*0.25);
                if (row) CHECK(m->index(row-1,5).data().toULongLong()-id==quint64(n));
            }
        }
        CHECK(select->isEnabled());
        select->click();
        QTest::qWait(180);
        CHECK(count()==end && arm->isEnabled());
    }
    if (snapshot) {
        stage="switch instruction and refresh DWARF";
        auto *choices=page.findChild<QComboBox*>("sourceCandidates");
        CHECK(choices);
        for (const auto &statement:{"residual = std::int32_t","counter = frame_id;"}) {
            auto pos=code->textCursor();
            const auto at=code->toPlainText().indexOf(statement);
            CHECK(at>=0);
            pos.setPosition(at);
            code->setTextCursor(pos);
            if (!choices->currentData().isValid() && choices->count()>1) choices->setCurrentIndex(1);
            CHECK(select->isEnabled());
            select->click();
            CHECK(QTest::qWaitFor([&]{return threads->isEnabled();},10000));
            const auto rows=watch->findItems("velocity",Qt::MatchExactly);
            const bool after=QString(statement).startsWith("counter");
            CHECK(rows.size()==1 && rows.front()->flags().testFlag(Qt::ItemIsUserCheckable)==after);
            // M11.3 keeps the old point and restores its own selection and history.
            CHECK(rows.front()->checkState(0)==(after?Qt::Checked:Qt::Unchecked));
            CHECK(after?count()>0:!count());
        }
        auto *points=page.findChild<QTreeWidget*>("pointList");
        CHECK(points && points->topLevelItemCount()==2);
        points->topLevelItem(0)->setCheckState(0,Qt::Unchecked);
        points->setCurrentItem(points->topLevelItem(1));
        remove->click();
        CHECK(points->topLevelItemCount()==1 && count()>0 && points->isVisible() && !arm->isEnabled());
        points->topLevelItem(0)->setCheckState(0,Qt::Checked);
        CHECK(arm->isEnabled());
        qInfo("PASS new instruction refresh, pre-declaration field unavailable");
    }
    stage="remove / refresh / disconnect";
    remove->click();
    CHECK(!arm->isEnabled() && !count());
    select->click();
    CHECK(QTest::qWaitFor([&]{return threads->isEnabled() && find("ew-parse")>=0;},20000));
    threads->setCurrentIndex(find("ew-parse"));
    page.findChild<QPushButton*>("pointRefresh")->click();
    CHECK(QTest::qWaitFor([&]{return arm->isEnabled();},5000));
    if (snapshot) {
        const auto rows=watch->findItems("frame_id",Qt::MatchExactly);
        CHECK(rows.size()==1);
        rows.front()->setCheckState(0,Qt::Checked);
    }
    CHECK(confirm(true));
    CHECK(QTest::qWaitFor([&]{return count()>=8;},5000));
    session.stop();
    CHECK(QTest::qWaitFor([&]{return !unload->isEnabled() && !arm->isEnabled() && !session.device().online;},15000));
    CHECK(count()>=8);
    const auto saved=count();
    select->click();
    CHECK(count()==saved && !arm->isEnabled());
    if (snapshot) {
        const auto rows=watch->findItems("frame_id",Qt::MatchExactly);
        CHECK(scope->property("channels").toInt()==1 && rows.size()==1);
        CHECK(rows.front()->text(1)==table->model()->index(0,5).data().toString());
    }
    qInfo("PASS point selection, confirmation, pause, disarm, removal and disconnect");
    return 0;
}
