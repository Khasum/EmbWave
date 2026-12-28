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
#include <QElapsedTimer>
#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QTreeWidget>
#include <algorithm>
#include <array>
#include <cstdio>
#include <ctime>
#ifdef Q_OS_WIN
#include <windows.h>
#include <psapi.h>
#endif

using namespace monitor;

// Dedicated point-impact --stream HZ only. Use an explicitly pinned host.
#define CHECK(e) do { if (!(e)) { qCritical("Failure in %s, line %d",stage,__LINE__); return 1; } } while(false)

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

double cpuMs() {
#ifdef Q_OS_WIN
    FILETIME born,exit,kernel,user;
    if (!GetProcessTimes(GetCurrentProcess(),&born,&exit,&kernel,&user)) return -1;
    auto ticks=[](FILETIME time){return (quint64(time.dwHighDateTime)<<32)|time.dwLowDateTime;};
    return (ticks(kernel)+ticks(user))/10000.;
#else
    return std::clock()*1000./CLOCKS_PER_SEC;
#endif
}
} // namespace

int main(int argc,char **argv) {
    if (!qEnvironmentVariableIsSet("EMBWAVE_IMPACT_PID")) return 77;
    const int hz=qEnvironmentVariableIntValue("EMBWAVE_IMPACT_HZ");
    const int duration=qEnvironmentVariable("EMBWAVE_IMPACT_MS","3000").toInt();
    const char *stage="fixture";
    CHECK((hz==1000 || hz==5000 || hz==10000) && duration>=500 && duration<=20000);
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
    const int pid=qEnvironmentVariableIntValue("EMBWAVE_IMPACT_PID");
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
    const auto sources=files->findItems("point_impact_target.cpp",Qt::MatchExactly|Qt::MatchRecursive);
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
    CHECK(QTest::qWaitFor([&]{return code->toPlainText().contains("sent = ");},10000));

    stage="four sites, eight fields";
    auto *select=button("sourceSetPoint"),*arm=button("pointArm"),*stop=button("pointDisarm");
    auto *threads=page.findChild<QComboBox*>("pointThread");
    auto *pc=page.findChild<QComboBox*>("sourceCandidates");
    auto *budget=page.findChild<QLabel*>("pointBudget");
    auto *state=page.findChild<QLabel*>("pointStatus");
    auto *points=tree("pointList"),*watch=tree("pointLocals"),*frames=tree("frameList");
    auto *quality=page.findChild<QLabel*>("frameQuality");
    CHECK(select && arm && stop && threads && budget && pc && points && watch && frames && state && quality);
    auto running=[&]{return budget->property("running").toInt();};
    using Counts=std::array<int,4>;
    auto counts=[&](int column){
        Counts result{};
        for (int i=0;i<4;++i) result[i]=points->topLevelItem(i)->text(column).toInt();
        return result;
    };
    const QStringList fields{"frame_id","value1","value2","value3","value4","value5","value6","value7"};
    const QStringList names{"received","parsed","processed","sent"};
    Counts lines;
    for (int i=0;i<4;++i) {
        auto cursor=code->textCursor();
        const auto at=code->toPlainText().indexOf(names[i]+" = ");
        CHECK(at>=0);
        cursor.setPosition(at);
        lines[i]=cursor.blockNumber()+1;
        code->setTextCursor(cursor);
        code->centerCursor();
        if (!pc->currentData().isValid() && pc->count()>1) pc->setCurrentIndex(1);
        CHECK(select->isEnabled());
        select->click();
        CHECK(QTest::qWaitFor([&]{
            return points->topLevelItemCount()==i+1 && threads->isEnabled() && threads->findData(pid)>=0;
        },15000));
        threads->setCurrentIndex(threads->findData(pid));
        CHECK(threads->currentText().startsWith("ew-impact"));
        for (const auto &name:fields) {
            const auto rows=watch->findItems(name,Qt::MatchExactly);
            if (rows.size()!=1 || !rows.first()->flags().testFlag(Qt::ItemIsUserCheckable)) {
                qWarning()<<"unavailable field"<<name<<"at line"<<lines[i];
                return 2;
            }
            rows.first()->setCheckState(0,Qt::Checked);
            CHECK(rows.first()->checkState(0)==Qt::Checked);
        }
    }
    CHECK(modal(button("frameConfigure"),"framePlan",[](QDialog *dialog){
        for (auto tag:QString("ABCD")) {
            auto *key=dialog->findChild<QComboBox*>("frameKey_"+QString(tag));
            if (!key || key->currentText()!="frame_id") return false;
        }
        auto *ok=dialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok);
        if (!ok || !ok->isEnabled()) return false;
        ok->click();
        return true;
    }));
    stage="arm";
    CHECK(modal(arm,"pointConfirm",[&](QDialog *dialog){
        auto *box=qobject_cast<QMessageBox*>(dialog);
        if (!box) return false;
        const auto body=box->text()+box->detailedText();
        for (auto line:lines) if (!body.contains(QString("point_impact_target.cpp:%1").arg(line))) return false;
        if (!body.contains("ew-impact") || !body.contains("value7")) return false;
        box->button(QMessageBox::Yes)->click();
        return true;
    }));

    // The observed UI window excludes startup, a short warm-up and the
    // disarm drain. Per-point lifetime counters include all three.
    QJsonObject report{{"target_hz",hz},{"requested_ms",duration}};
    report["arm_reply"]=QTest::qWaitFor([&]{
        return running() || arm->isEnabled() || !stop->isEnabled();
    },15000);
    report["available"]=budget->property("available").toInt();
    if (running()==4) QTest::qWait(400);
    stage="steady window";
    const auto before=counts(7);
    auto after=before;
    bool steady=false;
    if (running()==4 && frames->isVisible()) {
        QEventLoop loop;
        QTimer pulse;
        pulse.setTimerType(Qt::PreciseTimer);
        QElapsedTimer wall;
        QList<qint64> gaps;
        qint64 last=0;
        QObject::connect(&pulse,&QTimer::timeout,&loop,[&]{
            const auto ns=wall.nsecsElapsed();
            gaps.append(ns-last);
            last=ns;
            if (ns>=duration*1000000LL || running()!=4) loop.quit();
        });
        const auto beginCpu=cpuMs();
        wall.start();
        pulse.start(10);
        loop.exec();
        pulse.stop();
        const auto elapsed=wall.nsecsElapsed()/1e6;
        const auto endCpu=cpuMs();
        after=counts(7);
        steady=running()==4 && elapsed>=duration;
        CHECK(!gaps.empty() && beginCpu>=0 && endCpu>=beginCpu);
        std::sort(gaps.begin(),gaps.end());
        report["elapsed_ms"]=elapsed;
        report["cpu_one_core_pct"]=100.*(endCpu-beginCpu)/elapsed;
        report["timer_count"]=int(gaps.size());
        report["timer10_p99_ms"]=gaps[(gaps.size()*99+99)/100-1]/1e6;
        report["timer10_max_ms"]=gaps.last()/1e6;
        int delta=0;
        for (int i=0;i<4;++i) delta+=after[i]-before[i];
        report["window_received"]=delta;
        report["window_records_s"]=1000.*delta/elapsed;
#ifdef Q_OS_WIN
        PROCESS_MEMORY_COUNTERS mem{};
        CHECK(GetProcessMemoryInfo(GetCurrentProcess(),&mem,sizeof(mem)));
        report["working_mib"]=mem.WorkingSetSize/1048576.;
        report["peak_working_mib"]=mem.PeakWorkingSetSize/1048576.;
#endif
    }
    stage="drain";
    if (stop->isEnabled()) stop->click();
    const bool drained=QTest::qWaitFor([&]{return !running() && arm->isEnabled();},8000);
    report["drained"]=drained;
    report["state"]=state->text();
    report["frame_window"]=quality->text();
    QJsonArray pointsJson;
    bool clean=drained && steady;
    const auto hits=counts(6),received=counts(7),lost=counts(8);
    for (int i=0;i<4;++i) {
        auto *item=points->topLevelItem(i);
        QJsonObject p{{"tag",item->text(0)},{"hits",hits[i]},{"received",received[i]},
                      {"lost",lost[i]},{"window_received",after[i]-before[i]},{"state",item->text(5)}};
        if (item->text(5)=="中断") p["reason"]=item->toolTip(5);
        pointsJson.append(p);
        clean&=item->text(5)=="已卸载" && hits[i]==received[i] && !lost[i] && after[i]>before[i];
    }
    report["points"]=pointsJson;

    // Check one retained complete frame against the target's independent
    // sequence formula. Capture the screenshot outside the timed interval.
    stage="retained frame";
    int row=0;
    while (row<frames->topLevelItemCount() && frames->topLevelItem(row)->text(1)!="完整") ++row;
    auto *stages=tree("frameStages");
    const auto clickRow=[](QTreeWidget *tree,int index){
        auto *item=tree->topLevelItem(index);
        tree->scrollToItem(item);
        QTest::mouseClick(tree->viewport(),Qt::LeftButton,Qt::NoModifier,
                          tree->visualItemRect(item).center());
    };
    bool verified=false;
    if (drained && row<frames->topLevelItemCount() && stages && stages->topLevelItemCount()==4) {
        const auto id=frames->topLevelItem(row)->text(0).toULongLong();
        clickRow(frames,row);
        CHECK(id>0);
        for (int i=0;i<4;++i) {
            clickRow(stages,i);
            for (int j=0;j<8;++j) {
                const auto fieldsAtHit=watch->findItems(fields[j],Qt::MatchExactly);
                CHECK(fieldsAtHit.size()==1 && fieldsAtHit.first()->text(1).toULongLong()==id+j);
            }
        }
        verified=true;
        const auto out=qEnvironmentVariable("EMBWAVE_TEST_SCREENSHOTS");
        if (!out.isEmpty()) {
            page.resize(1740,1300);
            QTest::qWait(120);
            CHECK(QDir().mkpath(out) && page.grab().save(QDir(out).filePath(QString("impact-%1.png").arg(hz))));
        }
    }
    report["verified"]=verified;
    report["clean"]=clean && verified;
    const auto json=QJsonDocument(report).toJson(QJsonDocument::Compact);
    std::puts(json.constData());
    qInfo().noquote()<<"IMPACT"<<json;
    session.stop();
    return clean && verified?0:2;
}
