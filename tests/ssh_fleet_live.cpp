#include "window.h"
#include "ssh_ui_helpers.h"
#include "process_live.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDeadlineTimer>
#include <QDialog>
#include <QDir>
#include <QDragEnterEvent>
#include <QFileInfo>
#include <QHostAddress>
#include <QInputDialog>
#include <QLineEdit>
#include <QListWidget>
#include <QTreeWidget>
#include <QMessageBox>
#include <QMimeData>
#include <QSettings>
#include <QSpinBox>
#include <QTabWidget>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTest>
#include <array>
#include <cmath>
#include <memory>

using namespace live_test;

namespace {

struct Endpoint {
    QString alias, user, fingerprint;
    quint16 port;
    int interval;

    bool complete() const {
        return port && !user.isEmpty() && fingerprint.startsWith("SHA256:") && fingerprint.size() == 50;
    }
};

bool submit(QDialog &dialog, const Endpoint &target, const QString &key) {
    auto *host = visible<QLineEdit>(dialog, "hostEdit");
    auto *port = visible<QSpinBox>(dialog, "portEdit");
    auto *alias = visible<QLineEdit>(dialog, "aliasEdit");
    auto *user = visible<QLineEdit>(dialog, "userEdit");
    auto *method = visible<QComboBox>(dialog, "authMethod");
    auto *retry = visible<QCheckBox>(dialog, "autoReconnect");
    auto *interval = visible<QComboBox>(dialog, "intervalEdit");
    if (!host || !port || !alias || !user || !method || !retry || !interval) return false;
    host->setText("127.0.0.1");
    port->setValue(target.port);
    alias->setText(target.alias);
    user->setText(target.user);
    retry->setChecked(true);
    if (target.interval != 1000) interval->setCurrentIndex(interval->findData(target.interval));
    if (interval->currentData().toInt() != target.interval) return false;
    method->setCurrentIndex(1);
    auto *path = visible<QLineEdit>(dialog, "keyEdit");
    if (!path) return false;
    path->setText(key);
    return click(dialog, "connectDevice");
}

bool confirm(QMessageBox &prompt, const Endpoint &target) {
    const auto lines = (prompt.text() + "\n" + prompt.informativeText()).split('\n');
    auto *yes = prompt.button(QMessageBox::Yes);
    if (prompt.objectName() != "trustHost" || !yes || !lines.contains(target.fingerprint)
        || !prompt.text().contains(QString("[127.0.0.1]:%1").arg(target.port))) return false;
    QTimer::singleShot(0, yes, &QAbstractButton::click);
    return true;
}

bool press(QWidget &window, const char *name) {
    auto *button = visible<QPushButton>(window, name);
    if (!button || !button->isEnabled()) return false;
    button->click();
    return true;
}

// Exercise the real catalog's drag payload, including this machine's
// interface name and persisted profile ID. Qt offscreen has no native drag loop.
bool dropLoopback(QWidget &window,const QString &alias,const QString &direction,QPoint at) {
    auto *tree=visible<QTreeWidget>(window,"metricTree");
    auto *surface=visible<QWidget>(window,"dashboardSurface");
    if (!tree || !surface) return false;
    for (QTreeWidgetItemIterator it(tree); *it; ++it) {
        auto *item=*it;
        if (!item->text(0).endsWith(direction) || !item->parent() || item->parent()->text(0)!="lo") continue;
        auto *root=item;
        while (root->parent()) root=root->parent();
        if (root->text(0)!=alias) continue;
        std::unique_ptr<QMimeData> data(tree->model()->mimeData({tree->indexFromItem(item)}));
        if (!data) return false;
        QDragEnterEvent enter(at,Qt::CopyAction,data.get(),Qt::LeftButton,Qt::NoModifier);
        QApplication::sendEvent(surface,&enter);
        if (!enter.isAccepted()) return false;
        QDropEvent drop(at,Qt::CopyAction,data.get(),Qt::LeftButton,Qt::NoModifier);
        QApplication::sendEvent(surface,&drop);
        QApplication::processEvents();
        return drop.isAccepted();
    }
    return false;
}

bool capture(QWidget &widget, const QString &name) {
    const auto output = qEnvironmentVariable("EMBWAVE_TEST_SCREENSHOTS");
    if (output.isEmpty()) return true;
    QApplication::processEvents();
    return QDir().mkpath(output) && widget.grab().save(QDir(output).filePath(name + ".png"));
}

} // namespace

// Only identify the failing stage. Credentials, fingerprints and readings
// from the monitored systems must stay out of default test output.
#define CHECK(expr) do { if (!(expr)) { qCritical("Fleet test failed at %s, line %d", stage, __LINE__); return 1; } } while (false)

int main(int argc, char **argv) {
    const auto key = qEnvironmentVariable("EMBWAVE_FLEET_KEY");
    if (key.isEmpty()) {
        qInfo("Skipped: set EMBWAVE_FLEET_KEY and both local SSH endpoints to enable the fleet test");
        return 77;
    }
    const char *stage = "local SSH settings";
    Endpoint a{"WSL-A", qEnvironmentVariable("EMBWAVE_A_USER"), qEnvironmentVariable("EMBWAVE_A_FINGERPRINT"),
               qEnvironmentVariable("EMBWAVE_A_PORT").toUShort(), 1000};
    Endpoint b{"WSL-B", qEnvironmentVariable("EMBWAVE_B_USER"), qEnvironmentVariable("EMBWAVE_B_FINGERPRINT"),
               qEnvironmentVariable("EMBWAVE_B_PORT").toUShort(), 500};
    CHECK(QFileInfo(key).isFile() && a.complete() && b.complete() && a.port != b.port);
    QApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);
    QTemporaryDir isolated;
    CHECK(isolated.isValid());
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, isolated.path());
    QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope, isolated.path());

    // Only A goes through the loopback relay. B is independently connected.
    Relay relay("127.0.0.1", a.port);
    relay.setProxy(QNetworkProxy::NoProxy);
    CHECK(relay.listen(QHostAddress::LocalHost));
    a.port = relay.serverPort();
    monitor::Window window;
    window.resize(1440, 860);
    window.show();
    const auto online = [&] { return window.property("liveOnline").toBool(); };
    const auto sequence = [&] { return window.property("liveSeq").toULongLong(); };
    const auto session = [&] { return window.property("liveSession").toString(); };
    const auto interval = [&] { return window.property("intervalMs").toInt(); };
    const auto pid = [&] { return window.property("collectorPid").toInt(); };
    const auto state = [&] { return window.property("connectionState").toString(); };

    QDeadlineTimer deadline;
    QTimer prompts;
    const Endpoint *pending = nullptr;
    bool submitted = false, trusted = false, failed = false, removingA = false, naming = false;
    QString previous;
    QObject::connect(&prompts, &QTimer::timeout, &app, [&] {
        if (qEnvironmentVariableIsSet("EMBWAVE_TEST_TRACE") && state() != previous) {
            previous = state();
            qInfo().noquote() << stage << previous;
        }
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog) return;
        if (naming) {
            if (auto *box=qobject_cast<QInputDialog *>(dialog)) {
                naming=false;
                box->setTextValue("WSL 双机对照");
                box->accept();
                return;
            }
        }
        if (removingA && !failed && !deadline.hasExpired()) {
            auto *message = qobject_cast<QMessageBox *>(dialog);
            auto *yes = message ? message->button(QMessageBox::Yes) : nullptr;
            if (yes && message->windowTitle() == "移除设备") {
                removingA = false;
                QTimer::singleShot(0, yes, &QAbstractButton::click);
                return;
            }
        }
        if (pending && !deadline.hasExpired() && !failed) {
            if (auto *message = qobject_cast<QMessageBox *>(dialog)) {
                if (submitted && !trusted && confirm(*message, *pending)) {
                    trusted = true;
                    return;
                }
            } else if (!submitted && submit(*dialog, *pending, key)) {
                submitted = true;
                return;
            }
        }
        failed = true;
        dialog->reject();
    });
    prompts.start(30);
    const auto wait = [&](int ms, auto condition) {
        deadline.setRemainingTime(ms);
        while (!failed && !deadline.hasExpired()) {
            if (condition()) return !failed;
            QTest::qWait(20);
        }
        return false;
    };
    const auto add = [&](const Endpoint &target) {
        pending = &target;
        submitted = trusted = false;
        const bool ok = click(window, "addDevice") && wait(35000, [&] {
            return trusted && online() && !session().isEmpty() && pid() > 0
                && interval() == target.interval && sequence() >= 3;
        });
        pending = nullptr;
        return ok;
    };

    stage = "private key login A";
    CHECK(add(a));
    const auto distro=qEnvironmentVariable("EMBWAVE_PROCESS_WSL");
    if (!distro.isEmpty()) {
        stage = "WSL process lifecycle";
        CHECK(processLifecycle(window,distro));
    }
    const auto sa = session();
    const auto first = sequence();
    const int initial = relay.accepted;
    stage = "private key login B";
    CHECK(add(b));
    const auto sb = session();
    CHECK(sa != sb && relay.accepted == initial);
    auto *left = visible<QPushButton>(window, "device0");
    auto *right = visible<QPushButton>(window, "device1");
    auto *fleet = visible<QTableWidget>(window, "fleet");
    CHECK(left && right && right->isChecked() && fleet && fleet->rowCount() == 2);
    CHECK(fleet->currentRow() == 1);
    stage = "table and sidebar selection";
    QTest::mouseClick(fleet->viewport(), Qt::LeftButton, Qt::NoModifier,
                      fleet->visualRect(fleet->model()->index(0, 0)).center());
    CHECK(left->isChecked() && online() && session() == sa && interval() == a.interval);
    CHECK(wait(4000, [&] { return sequence() > first; }));
    auto *nic = visible<QComboBox>(window, "interfaceSelector");
    auto *unit = visible<QComboBox>(window, "rateUnit");
    auto *graph = visible<QWidget>(window, "liveNetwork");
    CHECK(nic && unit && graph && nic->findData("lo") > 0);
    nic->setCurrentIndex(nic->findData("lo"));
    CHECK(nic->currentData().toString() == "lo");
    CHECK(fleet->item(0, 4) && fleet->item(0, 4)->toolTip().contains("lo"));
    right->click();
    CHECK(fleet->currentRow() == 1 && session() == sb && interval() == b.interval);
    CHECK(nic->currentIndex() == 0);
    const auto baselineB = sequence();
    left->click();
    CHECK(nic->currentData().toString() == "lo");
    qInfo("PASS: two pinned SSH sessions at 1000 ms and 500 ms, bidirectional selection and independent NICs");

    if (qEnvironmentVariableIsSet("EMBWAVE_FLEET_FULL_MINUTE")) {
        stage = "one minute of concurrent monitoring";
        // Count from when both devices are online. The optional M5 probe
        // can have advanced A by seconds or minutes before B even started.
        const auto baselineA = sequence();
        CHECK(wait(71000, [&] {
            if (!online() || session() != sa || relay.accepted != initial || !right->property("online").toBool())
                failed = true;
            return sequence() >= baselineA + 61;
        }));
        right->click();
        CHECK(wait(7000, [&] { return online() && session() == sb && sequence() >= baselineB + 121; }));
        left->click();
        CHECK(online() && session() == sa);
        qInfo("PASS: both one-minute history buffers filled without reconnect");
    }

    stage = "pause and rate conversion";
    unit->setCurrentIndex(0);
    const bool requireTraffic = qEnvironmentVariableIsSet("EMBWAVE_FLEET_TRAFFIC");
    if (requireTraffic) {
        // An external workload supplies loopback traffic on A. Use a single
        // frozen frame for both units, even if that workload varies over time.
        CHECK(wait(12000, [&] {
            return online() && session() == sa && nic->currentData().toString() == "lo"
                && fleet->item(0, 4)->data(Qt::UserRole).toDouble() > 0.01
                && fleet->item(0, 5)->data(Qt::UserRole).toDouble() > 0.01;
        }));
    }
    CHECK(press(window, "pause"));
    const auto frozen = sequence();
    std::array<double, 4> rates{};
    for (int i = 0; i < 4; ++i) {
        auto *cell = fleet->item(i / 2, 4 + i % 2);
        CHECK(cell && cell->data(Qt::UserRole).isValid() && cell->text().contains("MB/s"));
        rates[i] = cell->data(Qt::UserRole).toDouble();
        CHECK(std::isfinite(rates[i]));
    }
    CHECK(!requireTraffic || (rates[0] > 0.01 && rates[1] > 0.01));
    unit->setCurrentIndex(1);
    CHECK(graph->accessibleDescription().contains("Mbit/s"));
    for (int i = 0; i < 4; ++i) {
        auto *cell = fleet->item(i / 2, 4 + i % 2);
        CHECK(cell && cell->text().contains("Mbit/s"));
        CHECK(cell->data(Qt::UserRole).toDouble() == rates[i] * 8);
    }
    if (requireTraffic) qInfo("PASS: nonzero loopback RX and TX converted to exactly eight times the MB/s readings");
    QTest::qWait(2400);
    CHECK(sequence() == frozen && press(window, "pause"));
    CHECK(sequence() > frozen && session() == sa);
    CHECK(capture(window, "fleet-overview"));
    window.resize(1280, 720);
    CHECK(press(window, "themeSwitch") && capture(window, "fleet-compact-light"));
    CHECK(press(window, "themeSwitch"));
    window.resize(1440, 860);
    unit->setCurrentIndex(0);

    stage = "system detail tabs";
    CHECK(press(window, "metricDetails"));
    auto *details = visible<QDialog>(window, "deviceDetails");
    CHECK(details);
    auto *tabs = visible<QTabWidget>(*details, "metricTabs");
    CHECK(tabs && tabs->count() >= 4);
    const char *tables[] = {"systemMetrics", "coreMetrics", "networkMetrics", "filesystemMetrics"};
    for (int i = 0; i < 4; ++i) {
        tabs->setCurrentIndex(i);
        auto *table = visible<QTableWidget>(*details, tables[i]);
        CHECK(table && table->rowCount() > 0);
        if (i == 0) {
            CHECK(!table->findItems(fleet->item(0, 1)->text(), Qt::MatchExactly).isEmpty());
            CHECK(!table->findItems("1000 ms", Qt::MatchExactly).isEmpty());
        } else if (i == 1) {
            auto *modes = visible<QTableWidget>(*details, "cpuModes");
            CHECK(modes && modes->rowCount() == 9 && modes->item(0, 1)->text().endsWith('%'));
            CHECK(table->item(0, 2)->text().endsWith('%'));
        } else if (i == 2) {
            const auto loopback = table->findItems("lo", Qt::MatchExactly);
            CHECK(loopback.size() == 2);
            QStringList directions;
            for (auto *nicName : loopback) {
                const int row = nicName->row();
                directions.append(table->item(row, 1)->text());
                for (int col = 3; col <= 10; ++col) {
                    bool numeric = false;
                    table->item(row, col)->text().toDouble(&numeric);
                    CHECK(numeric);
                }
            }
            CHECK(directions.contains("RX") && directions.contains("TX"));
        } else {
            const auto root = table->findItems("/", Qt::MatchExactly);
            CHECK(!root.isEmpty() && table->item(root.first()->row(), 2)->text().toDouble() > 0);
        }
        CHECK(capture(*details, QString::fromLatin1(tables[i])));
    }
    details->close();
    CHECK(press(window, "device1") && session() == sb);
    qInfo("PASS: pause/resume, rate units, system, CPU, per-interface and filesystem details");

    stage = "cross-device dashboard";
    CHECK(press(window, "nav2"));
    naming=true;
    CHECK(press(window,"workspaceNew") && !naming && !failed);
    CHECK(dropLoopback(window,a.alias,"TX",{10,10}));
    auto *custom=visible<QWidget>(window,"dashboardNetwork");
    CHECK(custom && dropLoopback(window,b.alias,"RX",custom->geometry().center()));
    CHECK(custom->accessibleDescription().contains(a.alias) && custom->accessibleDescription().contains(b.alias));
    CHECK(custom->accessibleDescription().count("lo")==2);
    auto *customWindow=visible<QComboBox>(window,"chartWindow");
    CHECK(customWindow);
    customWindow->setCurrentIndex(customWindow->findData(30));
    CHECK(press(window,"primary") && custom->property("windowSeconds")==30);
    CHECK(capture(window,"fleet-custom"));
    CHECK(press(window,"workspace0") && press(window,"editDashboard"));
    qInfo("PASS: created a named workspace by dropping A TX and B RX from two live metric trees");
    auto *title = visible<QLineEdit>(window, "chartTitle");
    auto *lines = visible<QListWidget>(window, "chartSeries");
    auto *chartUnit = visible<QComboBox>(window, "chartUnit");
    CHECK(title && lines && lines->count() == 2 && chartUnit);
    title->setText("WSL 双端吞吐量");
    chartUnit->setCurrentIndex(chartUnit->findData("Mbit/s"));
    CHECK(capture(window, "fleet-edit"));
    CHECK(press(window, "primary"));
    auto *chart = visible<QWidget>(window, "dashboardNetwork");
    CHECK(chart);
    const auto traffic = [&] { return chart->accessibleDescription(); };
    CHECK(traffic().contains(a.alias) && traffic().contains(b.alias) && traffic().contains("lo"));
    CHECK(traffic().contains("Mbit/s") && chart->property("chartTitle")=="WSL 双端吞吐量");
    CHECK(!traffic().contains("离线") && !traffic().contains("接口不可用"));
    CHECK(capture(window, "fleet-dashboard"));

    // Keep B selected: every sample observed while A is unavailable must
    // still belong to the original B session. No process ID comparison across
    // the two WSL distributions (their PID namespaces can reuse numbers).
    stage = "isolated transport loss";
    auto previousB = sequence();
    const auto checkB = [&] {
        const auto current = sequence();
        if (!online() || session() != sb || interval() != b.interval || current < previousB)
            failed = true;
        previousB = current;
    };
    relay.pauseAccepting();
    relay.cut();
    CHECK(wait(9500, [&] {
        checkB();
        return !left->property("online").toBool() && traffic().contains("离线");
    }));
    const auto start = sequence();
    CHECK(wait(7000, [&] {
        checkB();
        return sequence() >= start + 3;
    }));
    CHECK(right->property("online").toBool());
    auto *rightCpu = visible<QWidget>(window, "dashboardCpuRight");
    CHECK(rightCpu && rightCpu->accessibleName().contains(b.alias)
          && rightCpu->accessibleDescription().endsWith('%'));
    CHECK(traffic().count("离线") == 1 && traffic().contains(b.alias));
    CHECK(capture(window, "fleet-outage"));
    stage = "independent reconnect";
    relay.resumeAccepting();
    CHECK(wait(35000, [&] {
        checkB();
        return left->property("online").toBool() && !traffic().contains("离线");
    }));
    CHECK(relay.accepted > initial && traffic().contains(a.alias) && traffic().contains(b.alias));
    const auto after = sequence();
    CHECK(press(window, "nav0") && press(window, "device0"));
    CHECK(wait(5000, [&] { return online() && sequence() >= 2; }));
    CHECK(session() != sa && session() != sb && !session().isEmpty() && pid() > 0);
    CHECK(interval() == a.interval && nic->currentData().toString() == "lo");
    CHECK(capture(window, "fleet-recovered"));
    qInfo("PASS: A reconnected with a fresh session, B kept advancing across the outage");

    stage = "change only A's sampling interval";
    const auto recovered = session();
    const int beforeInterval = relay.accepted;
    auto *period = visible<QComboBox>(window, "samplePeriod");
    CHECK(period && period->isEnabled() && period->currentData().toInt() == a.interval);
    const auto slower = period->findData(2000);
    CHECK(slower >= 0);
    period->setCurrentIndex(slower);
    period->activated(slower);
    CHECK(wait(35000, [&] {
        return online() && !session().isEmpty() && session() != recovered && interval() == 2000
               && sequence() >= 2;
    }));
    const auto restarted = session();
    CHECK(relay.accepted > beforeInterval && restarted != sa && restarted != sb);
    CHECK(press(window, "device1"));
    CHECK(online() && session() == sb && interval() == b.interval && sequence() > after);
    CHECK(press(window, "device0") && session() == restarted && interval() == 2000);
    left = visible<QPushButton>(window, "device0");
    CHECK(left);
    qInfo("PASS: live period change restarted A at 2000 ms while B stayed at 500 ms");

    stage = "manual disconnect";
    const int attempts = relay.accepted;
    CHECK(press(window, "disconnectLive"));
    CHECK(wait(10000, [&] { return !online() && state() == "已断开" && relay.idle(); }));
    CHECK(capture(window, "fleet-offline"));
    CHECK(press(window, "device1"));
    const auto stopping = sequence();
    CHECK(stopping > after);
    CHECK(wait(7000, [&] {
        checkB();
        if (left->property("online").toBool() || relay.accepted != attempts) failed = true;
        return sequence() >= stopping + 7;
    }));
    CHECK(press(window, "disconnectLive"));
    CHECK(wait(10000, [&] { return !online() && state() == "已断开"; }));
    CHECK(relay.accepted == attempts && relay.idle());
    window.close();

    stage = "separate host pins";
    QSettings saved(QSettings::IniFormat, QSettings::UserScope, "EmbWave", "desktop");
    CHECK(saved.value("devices/size").toInt() == 2);
    CHECK(saved.value("devices/1/intervalMs").toInt() == 2000);
    CHECK(saved.value("devices/2/intervalMs").toInt() == b.interval);
    CHECK(saved.value("devices/1/interface").toString() == "lo");
    CHECK(saved.contains("devices/2/interface") && saved.value("devices/2/interface").toString().isEmpty());
    const auto pin = [](const Endpoint &target) {
        return "trustedHosts/" + QString("[127.0.0.1]:%1").arg(target.port).toUtf8().toHex();
    };
    CHECK(saved.value(pin(a)).toString() == a.fingerprint);
    CHECK(saved.value(pin(b)).toString() == b.fingerprint);
    const auto profile = [&](int index) {
        QVariantMap values;
        saved.beginGroup(QString("devices/%1").arg(index));
        for (const auto &name : saved.childKeys()) values.insert(name, saved.value(name));
        saved.endGroup();
        return values;
    };
    const auto profileB = profile(2);
    CHECK(profileB.value("alias").toString() == b.alias && profileB.value("port").toUInt() == b.port);
    qInfo("PASS: independent manual cleanup, no unwanted reconnect, separate trust records");

    stage = "restore offline device preferences";
    monitor::Window reopened;
    reopened.show();
    QTest::qWait(250);
    auto *restoredNic = visible<QComboBox>(reopened, "interfaceSelector");
    auto *restoredPeriod = visible<QComboBox>(reopened, "samplePeriod");
    const auto idle = [&] {
        return !failed && relay.idle() && relay.accepted == attempts
            && !reopened.property("liveOnline").toBool() && reopened.property("liveSession").toString().isEmpty()
            && reopened.property("connectionState").toString() == "未连接";
    };
    CHECK(restoredNic && restoredPeriod && idle());
    CHECK(restoredNic->currentData().toString() == "lo" && restoredPeriod->currentData().toInt() == 2000);
    CHECK(press(reopened, "device1") && idle());
    CHECK(restoredNic->currentIndex() == 0 && restoredNic->currentData().toString().isEmpty());
    CHECK(restoredPeriod->currentData().toInt() == b.interval);
    CHECK(press(reopened, "device0") && idle());
    qInfo("PASS: reopened offline with independent NIC and period preferences");

    // Load the saved book with both devices offline and no live history.
    stage = "restore cross-device layout";
    CHECK(press(reopened, "nav2"));
    auto *restoredChart = visible<QWidget>(reopened, "dashboardNetwork");
    CHECK(restoredChart && restoredChart->property("chartTitle")=="WSL 双端吞吐量");
    CHECK(restoredChart->accessibleDescription().count("离线")==2);
    CHECK(restoredChart->accessibleDescription().contains(a.alias) &&
          restoredChart->accessibleDescription().contains(b.alias));
    CHECK(capture(reopened,"fleet-restored"));
    CHECK(press(reopened,"editDashboard"));
    auto *restoredUnit=visible<QComboBox>(reopened,"chartUnit");
    CHECK(restoredUnit && restoredUnit->currentData()=="Mbit/s");
    CHECK(press(reopened,"dashboardCancel") && press(reopened,"workspace2"));
    CHECK(restoredChart->property("windowSeconds")==30 && restoredChart->accessibleDescription().count("lo")==2);
    CHECK(press(reopened,"workspace0") && press(reopened,"nav0"));
    qInfo("PASS: restored saved chart name, units and both source identities offline");
    stage = "remove A and remap B";
    removingA = true;
    CHECK(click(reopened, "removeDevice"));
    CHECK(wait(4000, [&] {
        auto *table = visible<QTableWidget>(reopened, "fleet");
        return !removingA && table && table->rowCount() == 1;
    }));
    CHECK(idle() && press(reopened, "nav2"));
    auto *remaining = visible<QWidget>(reopened, "dashboardNetwork");
    CHECK(remaining);
    const auto labels = remaining->accessibleDescription().simplified();
    CHECK(labels.startsWith("TX 待匹配") && labels.contains("RX") && labels.contains(b.alias));
    CHECK(!labels.contains(a.alias) && labels.count("待匹配") == 1 && labels.count(b.alias) == 1);
    CHECK(press(reopened, "editDashboard"));
    auto *savedSeries = visible<QListWidget>(reopened, "chartSeries");
    CHECK(savedSeries && savedSeries->count()==2);
    CHECK(capture(reopened, "fleet-unbound"));
    CHECK(press(reopened, "dashboardCancel"));
    saved.sync();
    CHECK(saved.value("devices/size").toInt() == 1 && profile(1) == profileB && profile(2).isEmpty());
    CHECK(!saved.contains(pin(a)) && saved.value(pin(b)).toString() == b.fingerprint);
    CHECK(idle());
    reopened.close();
    qInfo("PASS: removed A left TX unbound, retained RX, SSH profile and trust for B");
    return 0;
}
