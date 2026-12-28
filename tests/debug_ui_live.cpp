#include "debug_page.h"
#include "window.h"
#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDockWidget>
#include <QFileDialog>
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

// The harness supplies a pinned SSH endpoint and launches the example via
// --watch-run. Do not persist credentials or take screenshots of the host.
#define CHECK(e) do { if (!(e)) { qCritical("Failure in %s, line %d",stage,__LINE__); return 1; } } while(false)

int main(int argc,char **argv) {
    if (!qEnvironmentVariableIsSet("EMBWAVE_WATCH_PID")) return 77;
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
    const int pid=qEnvironmentVariableIntValue("EMBWAVE_WATCH_PID");
    CHECK(pin.startsWith("SHA256:") && pin.size()==50 && config.port && pid>0 && !config.user.isEmpty());
    Window window; // Install the application's real palette and styles.
    Session session(config);
    DebugPage page;
    page.resize(1510,910);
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
    auto *vars=page.findChild<QTreeWidget*>("debugVars");
    auto *status=page.findChild<QLabel*>("debugStatus");
    auto *map=page.findChild<QPushButton*>("sourceMapping");
    auto *code=page.findChild<QPlainTextEdit*>("sourceCode");
    auto *rate=page.findChild<QComboBox*>("debugRate");
    auto *count=page.findChild<QSpinBox*>("debugCount");
    auto *chart=page.findChild<QWidget*>("debugChart");
    auto *start=page.findChild<QPushButton*>("debugApply");
    auto *pause=page.findChild<QPushButton*>("debugPause");
    CHECK(vars && status && map && code && rate && count && chart && start && pause);
    if (qEnvironmentVariableIsSet("EMBWAVE_TEST_NO_ACCESS")) {
        stage="permission";
        auto *stop=page.findChild<QPushButton*>("debugStop");
        CHECK(stop && QTest::qWaitFor([&]{return !stop->isEnabled();},20000));
        CHECK(!start->isEnabled() && !vars->topLevelItemCount());
        CHECK(status->text().contains("权限") || status->text().contains("拒绝"));
        CHECK(session.device().online);
        qInfo("PASS read denied, capture disabled, monitoring online");
        return 0;
    }
    // Optional fixture: a stripped program and an isolated, initially empty
    // cache. Only accept the exact matching Build ID for the test file.
    const auto symbols=qEnvironmentVariable("EMBWAVE_TEST_SYMBOLS");
    if (!symbols.isEmpty()) {
        stage="missing symbols";
        auto *import=page.findChild<QPushButton*>("debugSymbols");
        auto *stop=page.findChild<QPushButton*>("debugStop");
        CHECK(import && stop && QTest::qWaitFor([&]{return import->isEnabled() && !stop->isEnabled();},20000));
        CHECK(!start->isEnabled() && !vars->topLevelItemCount() && status->text().contains("调试"));
        stage="import symbols";
        bool chosen=false,approved=false;
        const auto expected=qEnvironmentVariable("EMBWAVE_TEST_BUILDID");
        CHECK(expected.size()>=8 && QFileInfo(symbols).isFile());
        QTimer prompt;
        QObject::connect(&prompt,&QTimer::timeout,&app,[&] {
            auto *modal=QApplication::activeModalWidget();
            if (!modal) return;
            if (auto *file=qobject_cast<QFileDialog*>(modal);file && !chosen) {
                chosen=true;
                file->selectFile(symbols);
                static_cast<QDialog*>(file)->accept();
            } else if (auto *box=qobject_cast<QMessageBox*>(modal)) {
                approved=chosen && box->text().endsWith("\n"+expected);
                if (approved) box->button(QMessageBox::Yes)->click();
                else box->reject();
            } else modal->close();
        });
        prompt.start(80);
        import->click();
        prompt.stop();
        CHECK(chosen && approved);
    }
    stage="catalog";
    CHECK(QTest::qWaitFor([&]{return vars->topLevelItemCount()>=8;},20000));
    stage="source map";
    const auto root=qEnvironmentVariable("EMBWAVE_TEST_SOURCE");
    if (!root.isEmpty()) {
        CHECK(QTest::qWaitFor([&]{return map->isEnabled();},20000));
        for (int mode:{0,1}) {
            bool applied=false;
            QTimer::singleShot(0,&page,[&]{
                auto *dialog=page.findChild<QDialog*>("sourceMappingDialog");
                if (!dialog) return;
                dialog->findChild<QComboBox*>("sourceMode")->setCurrentIndex(mode);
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
            CHECK(QTest::qWaitFor([&]{return code->toPlainText().contains("wave_sine = std::sin");},15000));
            CHECK(code->isReadOnly());
        }
        auto cursor=code->textCursor();
        cursor.setPosition(code->toPlainText().indexOf("wave_sine = std::sin"));
        code->setTextCursor(cursor);
        code->centerCursor();
        qInfo("PASS local + SSH source");
    }
    stage="select";
    QList<QTreeWidgetItem*> rows;
    for (const char *name:{"wave_sine","wave_triangle","telemetry.channels[1]","telemetry.gate",
                          "frame_count","telemetry.temperature","telemetry.channels[0]","sensor::serial"}) {
        const auto r=vars->findItems(name,Qt::MatchExactly);
        CHECK(r.size()==1);
        rows<<r.first();
        rows.last()->setCheckState(0,Qt::Checked);
    }
    auto n=[&]{return chart->property("samples").toLongLong();};
    stage="finite";
    for (int hz:{1000,5000,10000}) {
        rate->setCurrentIndex(rate->findData(1000000/hz));
        count->setValue(hz);
        CHECK(start->isEnabled());
        start->click();
        CHECK(QTest::qWaitFor([&]{return n()==hz && start->isEnabled();},10000));
        CHECK(chart->property("channels").toInt()==8 && rows.last()->text(2)=="18364758544493064720");
        qInfo().noquote()<<status->text();
    }
    stage="stream";
    count->setValue(0);
    rate->setCurrentIndex(1);
    start->click();
    CHECK(QTest::qWaitFor([&]{return n()>=1100 && pause->isEnabled();},8000));
    rows.last()->setCheckState(0,Qt::Unchecked);
    CHECK(QTest::qWaitFor([&]{return chart->property("channels").toInt()==7 && n()>0;},5000));
    for (int i=6;i>=3;--i) rows[i]->setCheckState(0,Qt::Unchecked);
    CHECK(QTest::qWaitFor([&]{return chart->property("channels").toInt()==3 && n()>=1300;},5000));
    pause->click();
    const auto before=n();
    QTest::qWait(260);
    CHECK(n()==before && !vars->isEnabled());
    stage="cursors";
    QTest::mouseClick(chart,Qt::LeftButton,{},QPoint(chart->width()/3,chart->height()/2));
    QTest::mouseClick(chart,Qt::RightButton,{},QPoint(chart->width()*2/3,chart->height()/2));
    CHECK(page.findChild<QLabel*>("debugMeasurement")->text().contains("Δt"));
    auto output=qEnvironmentVariable("EMBWAVE_TEST_SCREENSHOTS");
    if (!output.isEmpty()) {
        CHECK(QDir().mkpath(output));
        CHECK(page.grab().save(QDir(output).filePath("debug.png")));
    }
    pause->click();
    CHECK(QTest::qWaitFor([&]{return n()>before+100 && vars->isEnabled();},3000));
    stage="layout";
    page.findChild<QDockWidget*>("debugWatchDock")->setFloating(true);
    page.findChild<QPushButton*>("debugSave")->click();
    DebugPage restored;
    restored.refresh(&session);
    restored.show();
    CHECK(QTest::qWaitFor([&]{return restored.findChild<QDockWidget*>("debugWatchDock")->isFloating();}));
    CHECK(!restored.findChild<QPushButton*>("debugStop")->isEnabled());
    stage="disconnect";
    session.stop();
    CHECK(QTest::qWaitFor([&]{return !page.findChild<QPushButton*>("debugStop")->isEnabled();},15000));
    CHECK(n()>before);
    page.closeSession();
    qInfo("PASS live, reconfiguration, precision, pause, cursors, layout and disconnect");
    return 0;
}
