#include "window.h"
#include "watch_chart.h"
#include "ssh_ui_helpers.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QFileInfo>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPointer>
#include <QSet>
#include <QSettings>
#include <QSpinBox>
#include <QTableView>
#include <QTemporaryDir>
#include <QTest>
#include <QTreeWidget>

using namespace live_test;

namespace {
bool login(QDialog &dialog, quint16 port, const QString &user, const QString &key)
{
    auto *host=visible<QLineEdit>(dialog,"hostEdit");
    auto *number=visible<QSpinBox>(dialog,"portEdit");
    auto *alias=visible<QLineEdit>(dialog,"aliasEdit");
    auto *name=visible<QLineEdit>(dialog,"userEdit");
    auto *auth=visible<QComboBox>(dialog,"authMethod");
    auto *retry=visible<QCheckBox>(dialog,"autoReconnect");
    if (!host || !number || !alias || !name || !auth || !retry) return false;
    host->setText("127.0.0.1");
    number->setValue(port);
    alias->setText("WSL-A");
    name->setText(user);
    retry->setChecked(false);
    auth->setCurrentIndex(1);
    auto *path=visible<QLineEdit>(dialog,"keyEdit");
    if (!path) return false;
    path->setText(key);
    return click(dialog,"connectDevice");
}

bool choose(QComboBox *combo, int ms)
{
    const int row=combo->findData(ms);
    if (row<0 || !combo->isEnabled()) return false;
    combo->setCurrentIndex(row);
    combo->activated(row);
    return combo->currentData().toInt()==ms;
}

bool capture(QDialog &dialog)
{
    const auto out=qEnvironmentVariable("EMBWAVE_TEST_SCREENSHOTS");
    // Only the standalone example's Watch window may appear in the image.
    // Never capture the host desktop, the process list or connection prompts.
    if (out.isEmpty()) return true;
    return QDir().mkpath(out) && dialog.grab().save(QDir(out).filePath("watch.png"));
}
}

// The external harness owns the examples/watch_signals.cpp process. Never
// log a fingerprint, SSH user, path, catalog entry or live reading on failure.
#define CHECK(expr) do { if (!(expr)) { qCritical("Watch UI failed at %s, line %d",stage,__LINE__); return 1; } } while(false)

int main(int argc,char **argv)
{
    if (!qEnvironmentVariableIsSet("EMBWAVE_WATCH_PID")) {
        qInfo("Skipped: set EMBWAVE_WATCH_PID and the local fleet A SSH settings");
        return 77;
    }
    const char *stage="test fixture";
    const int pid=qEnvironmentVariableIntValue("EMBWAVE_WATCH_PID");
    const auto key=qEnvironmentVariable("EMBWAVE_FLEET_KEY");
    const auto user=qEnvironmentVariable("EMBWAVE_A_USER");
    const auto fingerprint=qEnvironmentVariable("EMBWAVE_A_FINGERPRINT");
    const auto port=qEnvironmentVariable("EMBWAVE_A_PORT").toUShort();
    CHECK(pid>0 && port && !user.isEmpty() && QFileInfo(key).isFile());
    CHECK(fingerprint.startsWith("SHA256:") && fingerprint.size()==50);
    QApplication app(argc,argv);
    app.setQuitOnLastWindowClosed(false);
    QTemporaryDir isolated;
    CHECK(isolated.isValid());
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,isolated.path());
    QSettings::setPath(QSettings::IniFormat,QSettings::SystemScope,isolated.path());
    monitor::Window window;
    window.resize(1440,860);
    window.show();
    const auto online=[&]{return window.property("liveOnline").toBool();};
    const auto sequence=[&]{return window.property("liveSeq").toULongLong();};
    bool submitted=false, trusted=false, failed=false;
    QTimer prompts;
    QObject::connect(&prompts,&QTimer::timeout,&app,[&] {
        auto *dialog=qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog) return;
        if (!failed && !submitted && login(*dialog,port,user,key)) {
            submitted=true;
            return;
        }
        auto *box=qobject_cast<QMessageBox *>(dialog);
        if (!failed && submitted && !trusted && box && box->objectName()=="trustHost" &&
            box->text().contains(QString("[127.0.0.1]:%1").arg(port)) &&
            box->text().split('\n').contains(fingerprint) && box->button(QMessageBox::Yes)) {
            trusted=true;
            box->button(QMessageBox::Yes)->click();
            return;
        }
        failed=true;
        dialog->reject();
    });
    prompts.start(30);
    const auto wait=[&](auto condition,int timeout=4000) {
        return QTest::qWaitFor([&]{return failed || condition();},timeout) && !failed;
    };
    stage="pinned SSH connection";
    CHECK(click(window,"addDevice"));
    CHECK(wait([&]{return trusted && online() && sequence()>=2;},35000));
    const auto session=window.property("liveSession");
    stage="select live process";
    CHECK(click(window,"nav1"));
    CHECK(wait([&]{return visible<QTableView>(window,"processTable");}));
    auto *table=visible<QTableView>(window,"processTable");
    auto *name=visible<QLabel>(window,"processName");
    CHECK(table && name);
    CHECK(wait([&] {
        auto *model=table->model();
        for (int i=0;i<model->rowCount();++i)
            if (model->index(i,1).data().toInt()==pid) {
                table->selectRow(i);
                return name->property("pid").toInt()==pid && name->property("started").toLongLong()>0;
            }
        return false;
    }));
    stage="open debug workspace from the process detail";
    CHECK(click(window,"processDebug"));
    CHECK(wait([&]{
        auto *vars=visible<QTreeWidget>(window,"debugVars");
        auto *target=visible<QLabel>(window,"debugIdentity");
        return vars && target && target->text().endsWith(QString::number(pid)) && vars->topLevelItemCount()>=8;
    },30000));
    CHECK(click(window,"debugStop"));
    CHECK(click(window,"nav1"));
    CHECK(wait([&]{return name->isVisible() && name->property("pid").toInt()==pid;}));
    stage="Watch window";
    CHECK(click(window,"processWatch"));
    CHECK(wait([&]{return visible<QDialog>(window,"watchDialog");}));
    QPointer<QDialog> dialog=visible<QDialog>(window,"watchDialog");
    dialog->resize(1260,700);
    auto *tree=visible<QTreeWidget>(*dialog,"watchVariables");
    auto *filter=visible<QLineEdit>(*dialog,"watchFilter");
    auto *period=visible<QComboBox>(*dialog,"watchPeriod");
    auto *span=visible<QComboBox>(*dialog,"watchSpan");
    auto *pause=visible<QPushButton>(*dialog,"watchPause");
    auto *clear=visible<QPushButton>(*dialog,"watchClear");
    auto *stacked=visible<QCheckBox>(*dialog,"watchStacked");
    auto *chart=dynamic_cast<monitor::WatchChart *>(visible<QWidget>(*dialog,"watchChart"));
    CHECK(tree && filter && period && span && pause && clear && stacked && chart);
    CHECK(period->currentData().toInt()==20 && span->currentData().toInt()==5000);
    const auto samples=[&]{return chart->property("samples").toInt();};
    const auto channels=[&]{return chart->property("channels").toInt();};
    const auto last=[&]{return chart->property("lastUs").toLongLong();};

    stage="DWARF catalog and filter";
    CHECK(wait([&]{return tree->topLevelItemCount()>0;},30000));
    const auto item=[&](const QString &label) {
        return tree->findItems(label,Qt::MatchExactly).value(0);
    };
    auto *sine=item("wave_sine");
    auto *triangle=item("wave_triangle");
    auto *gate=item("telemetry.gate");
    auto *serial=item("sensor::serial");
    auto *counter=item("frame_count");
    CHECK(sine && triangle && gate && serial && counter && item("telemetry.channels[1]"));
    CHECK(!sine->text(1).isEmpty() && channels()==0);
    filter->setText("wave_");
    CHECK(wait([&]{return !sine->isHidden() && !triangle->isHidden() && gate->isHidden();}));
    filter->clear();
    CHECK(wait([&]{return !serial->isHidden() && !gate->isHidden();}));
    stage="lossless uint64 and changing counter";
    const auto subscribe=[](QTreeWidgetItem *row,Qt::CheckState state) {
        if (row->isDisabled() || !(row->flags() & Qt::ItemIsUserCheckable)) return false;
        row->setCheckState(0,state);
        return row->checkState(0)==state;
    };
    CHECK(subscribe(serial,Qt::Checked) && subscribe(counter,Qt::Checked));
    CHECK(wait([&]{return channels()==2 && samples()>=3 && serial->text(2)=="18364758544493064720";}));
    const auto count=counter->text(2).toULongLong();
    CHECK(count>0 && wait([&]{return counter->text(2).toULongLong()>count;}));
    CHECK(subscribe(serial,Qt::Unchecked) && subscribe(counter,Qt::Unchecked));
    CHECK(wait([&]{return channels()==0;}));
    qInfo("PASS: live process, symbol filtering, exact uint64, changing counter, unsubscribe");

    stage="live waveform and sample timestamps";
    CHECK(subscribe(sine,Qt::Checked) && subscribe(triangle,Qt::Checked) && subscribe(gate,Qt::Checked));
    CHECK(wait([&]{return channels()==3 && samples()>=4 && last()>0;}));
    const auto first=last();
    const auto initial=chart->grab().toImage();
    bool high=false, low=false, rampHigh=false, rampLow=false;
    QSet<QString> gates;
    CHECK(wait([&] {
        bool ok=false;
        const auto y=sine->text(2).toDouble(&ok);
        high|=ok && y>.8;
        low|=ok && y<-.8;
        const auto v=triangle->text(2).toDouble(&ok);
        rampHigh|=ok && v>.75;
        rampLow|=ok && v<-.75;
        gates.insert(gate->text(2));
        return last()-first>5100000 && samples()>175 && high && low && rampHigh && rampLow && gates.size()>=2;
    },11000));
    CHECK(stacked->isChecked() && chart->stacked() && initial!=chart->grab().toImage());
    CHECK(capture(*dialog));
    qInfo("PASS: sine, triangle and gate, live three-channel rendering over a full five-second window");

    stage="pause and overlay";
    pause->click();
    CHECK(pause->isChecked());
    const auto frozen=last();
    const auto frame=chart->grab().toImage();
    const auto before=sequence();
    CHECK(wait([&]{return sequence()>before;}));
    QTest::qWait(250);
    CHECK(last()==frozen && frame==chart->grab().toImage());
    pause->click();
    CHECK(wait([&]{return last()>frozen;}));
    stacked->click();
    CHECK(wait([&]{return !chart->stacked();}));
    stage="change cadence and clear history";
    CHECK(choose(period,100));
    QTest::qWait(500);
    CHECK(clear->isEnabled());
    clear->click();
    CHECK(wait([&]{return samples()<10;},500));
    CHECK(wait([&]{return samples()>=4;}));
    const auto start=last();
    const int n=samples();
    CHECK(wait([&]{return samples()>=n+8;}));
    const auto mean=(last()-start)/(samples()-n);
    CHECK(mean>70000 && mean<160000);
    CHECK(choose(span,1000));
    CHECK(wait([&]{return span->currentData().toInt()==1000 && last()>start+1500000;}));
    qInfo("PASS: paused graph held its pixels, overlay, clear and 100 ms cadence");

    stage="independent close and disconnect";
    const auto previous=sequence();
    dialog->close();
    CHECK(wait([&]{return (!dialog || !dialog->isVisible()) && sequence()>previous;}));
    CHECK(online() && window.property("liveSession")==session && name->property("pid").toInt()==pid);
    stage="reopen and stop while paused";
    CHECK(click(window,"processWatch"));
    CHECK(wait([&]{return visible<QDialog>(window,"watchDialog");}));
    dialog=visible<QDialog>(window,"watchDialog");
    tree=visible<QTreeWidget>(*dialog,"watchVariables");
    chart=dynamic_cast<monitor::WatchChart *>(visible<QWidget>(*dialog,"watchChart"));
    period=visible<QComboBox>(*dialog,"watchPeriod");
    pause=visible<QPushButton>(*dialog,"watchPause");
    auto *status=visible<QLabel>(*dialog,"watchStatus");
    CHECK(tree && chart && period && pause && status);
    CHECK(wait([&]{return tree->topLevelItemCount()>=9;},30000));
    CHECK(channels()==0 && choose(period,10));
    for(int i=0;i<8;++i) CHECK(subscribe(tree->topLevelItem(i),Qt::Checked));
    tree->topLevelItem(8)->setCheckState(0,Qt::Checked);
    CHECK(tree->topLevelItem(8)->checkState(0)==Qt::Unchecked);
    CHECK(wait([&]{return channels()==8 && samples()>30;}));
    pause->click();
    const auto held=last();
    QTest::qWait(300);
    CHECK(click(window,"disconnectLive"));
    CHECK(wait([&]{return !online() && window.property("connectionState")=="已断开";},10000));
    CHECK(wait([&]{return status->text().startsWith("已停止");}));
    CHECK(held==last() && pause->isChecked());
    pause->click();
    CHECK(last()>held && !pause->isEnabled() && !period->isEnabled());
    dialog->close();
    window.close();
    qInfo("PASS: independent close, fresh subscription, eight-channel limit and frozen disconnect review");
    return 0;
}
