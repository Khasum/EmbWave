#pragma once

#include "ssh_ui_helpers.h"

#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QFileInfo>
#include <QLabel>
#include <QLineEdit>
#include <QProcess>
#include <QTableView>
#include <QTableWidget>
#include <QTest>

namespace live_test {

// A probe is owned by the test and exits on stdin EOF. Never operate on a
// process discovered via the monitor's table, even if a name or PID matches.
class WslProbe {
    QProcess process;
public:
    int start(const QString &distribution) {
        process.setWorkingDirectory(QFileInfo(QString::fromUtf8(__FILE__)).absolutePath());
        process.start("wsl.exe", {"-d",distribution,"--exec","python3","-u","process_probe.py"});
        if (!process.waitForStarted(5000) || !process.waitForReadyRead(8000)) return -1;
        return process.readLine().trimmed().toInt();
    }
    bool stop() {
        if (process.state()==QProcess::NotRunning) return true;
        process.write("stop\n");
        process.closeWriteChannel();
        return process.waitForFinished(4000) && process.exitCode()==0;
    }
    ~WslProbe() { stop(); }
};

// Optional AT-05/06 exercise against the first, one-second SSH endpoint.
// Failure reports the check and source line, never usernames or process data.
#define REQUIRE_STEP(expr) do { if (!(expr)) { qCritical("Process check failed on line %d: %s", __LINE__, #expr); return false; } } while (false)

inline bool processLifecycle(QWidget &window, const QString &distribution) {
    const bool extended=qEnvironmentVariableIsSet("EMBWAVE_PROCESS_EXTENDED");
    WslProbe left,right,replacement;
    const int a=left.start(distribution), b=right.start(distribution);
    REQUIRE_STEP(a>0 && b>0 && a!=b);
    const auto session=window.property("liveSession");
    const auto sequence=[&]{return window.property("liveSeq").toULongLong();};
    const auto shot=[&](const QString &name){
        const auto out=qEnvironmentVariable("EMBWAVE_TEST_SCREENSHOTS");
        if (out.isEmpty()) return true;
        QApplication::processEvents();
        return QDir().mkpath(out) && window.grab().save(QDir(out).filePath(name+".png"));
    };

    // Stay on the overview. No selection, pin or dashboard subscription.
    QTest::qWait(extended ? 45100 : 4300);
    REQUIRE_STEP(window.property("liveSession")==session);
    REQUIRE_STEP(click(window,"nav1"));
    REQUIRE_STEP(QTest::qWaitFor([&]{return visible<QTableView>(window,"processTable")!=nullptr;},2000));
    auto *table=visible<QTableView>(window,"processTable");
    auto *search=visible<QLineEdit>(window,"processSearch");
    auto *name=visible<QLabel>(window,"processName");
    auto *state=visible<QLabel>(window,"processState");
    auto *path=visible<QLabel>(window,"processPath");
    auto *pin=visible<QPushButton>(window,"processPin");
    auto *period=visible<QComboBox>(window,"processWindow");
    auto *cpu=visible<QWidget>(window,"processCpu");
    auto *rss=visible<QWidget>(window,"processRss");
    auto *threads=visible<QWidget>(window,"processThreads");
    REQUIRE_STEP(table && search && name && state && path && pin && period && cpu && rss && threads);
    auto *model=table->model();
    const auto row=[&](int pid) {
        for(int r=0; r<model->rowCount(); ++r)
            if(model->index(r,1).data().toInt()==pid) return r;
        return -1;
    };
    const auto pid=[&]{return name->property("pid").toInt();};
    const auto valid=[](QWidget *w){return w->property("validSamples").toInt();};
    search->setText("ew-m5-probe");
    REQUIRE_STEP(row(a)>=0 && row(b)>=0);
    table->selectRow(row(a));
    REQUIRE_STEP(pid()==a && name->text()=="ew-m5-probe");
    const auto started=name->property("started");
    REQUIRE_STEP(started.toLongLong()>0);
    for(auto *chart : {cpu,rss,threads})
        REQUIRE_STEP(valid(chart)>=(extended ? 41 : 2));
    qInfo("PASS: first inspection already had %d CPU, %d RSS and %d thread samples",
          valid(cpu),valid(rss),valid(threads));
    pin->click();
    table->sortByColumn(1,Qt::AscendingOrder);
    table->selectRow(row(b));
    REQUIRE_STEP(pid()==a && pin->isChecked());
    REQUIRE_STEP(QTest::qWaitFor([&]{return path->text().contains("/python3");},5000));
    REQUIRE_STEP(shot("processes-pinned"));
    const auto originalSize = window.size();
    window.resize(1280,720);
    REQUIRE_STEP(shot("processes-compact"));
    window.resize(originalSize);
    period->setCurrentIndex(period->findData(600));
    REQUIRE_STEP(QTest::qWaitFor([&]{return cpu->property("sampleSlots").toInt()==601;},4000));
    auto *pause=visible<QPushButton>(window,"pause");
    REQUIRE_STEP(pause && pause->isEnabled());
    pause->click();
    const int before=valid(rss);
    const auto frozen=sequence();
    QTest::qWait(extended ? 10200 : 2200);
    REQUIRE_STEP(sequence()==frozen && valid(rss)==before);
    pause->click();
    REQUIRE_STEP(valid(rss)>=before+(extended ? 9 : 1));
    REQUIRE_STEP(pid()==a && name->property("started")==started);
    qInfo("PASS: pause kept acquiring, independent selection, path subscription and pin");
    if (extended) {
        REQUIRE_STEP(QTest::qWaitFor([&]{return valid(rss)>61;},15000));
        REQUIRE_STEP(shot("processes-history"));
    }
    period->setCurrentIndex(period->findData(60));
    REQUIRE_STEP(left.stop());
    REQUIRE_STEP(QTest::qWaitFor([&]{return state->text().contains("已退出");},5000));
    const int saved=valid(cpu);
    const auto last=rss->property("lastValue");
    REQUIRE_STEP(saved>0 && pid()==a && last.toDouble()>0);
    const int c=replacement.start(distribution);
    REQUIRE_STEP(c>0 && c!=a && c!=b);
    REQUIRE_STEP(QTest::qWaitFor([&]{return row(c)>=0 && row(b)>=0;},5000));
    table->selectRow(row(c));
    QTest::qWait(1600);
    REQUIRE_STEP(pid()==a && valid(cpu)==saved && rss->property("lastValue")==last);
    REQUIRE_STEP(state->text().contains("已退出") && name->property("started")==started);
    REQUIRE_STEP(shot("processes-exit"));
    pin->click();
    REQUIRE_STEP(pid()==c && valid(rss)<10);
    REQUIRE_STEP(click(window,"processAllEvents"));
    REQUIRE_STEP(QTest::qWaitFor([&]{return visible<QTableWidget>(window,"processEventTable")!=nullptr;},2000));
    auto *events=visible<QTableWidget>(window,"processEventTable");
    int exitRow=-1;
    for (int i=0;i<events->rowCount();++i)
        if (events->item(i,3)->text().toInt()==a && events->item(i,1)->text()=="已退出") exitRow=i;
    REQUIRE_STEP(exitRow>=0);
    const auto index=events->model()->index(exitRow,2);
    events->scrollTo(index);
    QTest::mouseClick(events->viewport(),Qt::LeftButton,Qt::NoModifier,events->visualRect(index).center());
    REQUIRE_STEP(pid()==a && name->property("started")==started && valid(cpu)==saved);
    REQUIRE_STEP(state->text().contains("已退出") && !pin->isChecked());
    search->setText("ew-m5-probe");
    REQUIRE_STEP(row(c)>=0);
    table->selectRow(row(c));
    REQUIRE_STEP(pid()==c);
    qInfo("PASS: exit review remained frozen, same-name replacement had fresh data");
    if (extended) {
        REQUIRE_STEP(QTest::qWaitFor([&]{return row(a)<0;},65000));
        REQUIRE_STEP(row(b)>=0 && row(c)>=0 && pid()==c && window.property("liveSession")==session);
        qInfo("PASS: exited record expired while both running instances stayed selectable");
    }
    REQUIRE_STEP(right.stop() && replacement.stop());
    REQUIRE_STEP(click(window,"nav0"));
    REQUIRE_STEP(QTest::qWaitFor([&]{return visible<QWidget>(window,"fleet")!=nullptr;},2000));
    return true;
}

#undef REQUIRE_STEP
} // namespace live_test
