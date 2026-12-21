#include "window.h"

#include <QApplication>
#include <QCheckBox>
#include <QDeadlineTimer>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QHostAddress>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QNetworkProxy>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QTableView>
#include <QTableWidget>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <cstdio>
#include <utility>

namespace {

// A loopback-only relay keeps the fault injection local to this particular
// SSH client. No host routes, adapters or remote processes are manipulated.
class Relay final : public QTcpServer {
    QList<QTcpSocket *> sockets_;
    static void pump(QTcpSocket *from, QTcpSocket *to) {
        if (to->state() == QAbstractSocket::ConnectedState && from->bytesAvailable())
            to->write(from->readAll());
    }
    void forward(QTcpSocket *from, QTcpSocket *to) {
        connect(from, &QTcpSocket::readyRead, this, [=] { pump(from, to); });
        connect(from, &QTcpSocket::disconnected, this, [=] {
            pump(from, to);
            to->disconnectFromHost();
        });
        connect(from, &QTcpSocket::errorOccurred, this, [=](QAbstractSocket::SocketError) {
            if (from->state() == QAbstractSocket::UnconnectedState) to->disconnectFromHost();
        });
    }
public:
    int accepted = 0;
    explicit Relay(const QString &host) {
        connect(this, &QTcpServer::newConnection, this, [this, host] {
            while (auto *client = nextPendingConnection()) {
                auto *remote = new QTcpSocket(this);
                remote->setProxy(QNetworkProxy::NoProxy);
                sockets_ << client << remote;
                ++accepted;
                forward(client, remote);
                forward(remote, client);
                // SSH may write its banner before the upstream connection completes.
                connect(remote, &QTcpSocket::connected, this, [=] { pump(client, remote); });
                remote->connectToHost(host, 22);
            }
        });
    }
    void cut() {
        for (auto *socket : std::as_const(sockets_)) socket->abort();
    }
    bool idle() const {
        for (auto *socket : sockets_)
            if (socket->state() != QAbstractSocket::UnconnectedState) return false;
        return true;
    }
};

template<class Widget>
Widget *visible(QWidget &parent, const char *name) {
    for (auto *w : parent.findChildren<Widget *>(QString::fromLatin1(name)))
        if (w->isVisible()) return w;
    return nullptr;
}

bool click(QWidget &parent, const char *name) {
    auto *button = visible<QPushButton>(parent, name);
    if (!button || !button->isEnabled()) return false;
    // A click may run a modal event loop. Keep the timeout timer independent.
    QTimer::singleShot(0, button, &QPushButton::click);
    return true;
}

} // namespace

// Deliberately report only fixed stage names and line numbers. SSH failures,
// host details, fingerprints, process names and input values stay out of logs.
#define CHECK(expr) do { if (!(expr)) { qCritical("Live test failed at %s, line %d", stage, __LINE__); return 1; } } while (false)

int main(int argc, char **argv) {
    const auto host = qEnvironmentVariable("EMBWAVE_HOST").trimmed();
    const auto user = qEnvironmentVariable("EMBWAVE_USER").trimmed();
    const auto fingerprint = qEnvironmentVariable("EMBWAVE_FINGERPRINT").trimmed();
    auto password = qEnvironmentVariable("EMBWAVE_PASSWORD");
    qunsetenv("EMBWAVE_PASSWORD");
    if (host.isEmpty() || user.isEmpty() || password.isEmpty() ||
        !fingerprint.startsWith("SHA256:") || fingerprint.size() != 50) {
        qInfo("Skipped: explicit live host, user, password and SHA256 fingerprint required");
        return 77;
    }
    QApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);
    const char *stage = "initialization";
    QTemporaryDir isolated;
    CHECK(isolated.isValid());
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, isolated.path());
    QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope, isolated.path());
    const bool direct = qEnvironmentVariableIsSet("EMBWAVE_TEST_DIRECT");
    Relay relay(host);
    relay.setProxy(QNetworkProxy::NoProxy);
    CHECK(direct || relay.listen(QHostAddress::LocalHost, 0));
    monitor::Window window;
    window.resize(1440, 860);
    window.show();
    const auto shots = qEnvironmentVariable("EMBWAVE_TEST_SCREENSHOTS");
    const auto capture = [&](const char *name) {
        if (shots.isEmpty()) return true;
        QTest::qWait(100);
        return QDir().mkpath(shots) && window.grab().save(QDir(shots).filePath(name));
    };

    bool submitted = false, trusted = false, failed = false;
    QString lastStatus;
    QDeadlineTimer deadline(3000);
    QTimer prompts;
    QObject::connect(&prompts, &QTimer::timeout, &app, [&] {
        const QString current = window.property("connectionState").toString();
        if (lastStatus != current && qEnvironmentVariableIsSet("EMBWAVE_TEST_TRACE")) {
            lastStatus = current;
            std::fprintf(stderr, "%s\n", current.toUtf8().constData());
        }
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog) return;
        if (failed || deadline.hasExpired()) {
            failed = true;
            dialog->reject();
            return;
        }
        if (auto *message = qobject_cast<QMessageBox *>(dialog)) {
            const auto contents = message->text() + "\n" + message->informativeText();
            auto *yes = message->button(QMessageBox::Yes);
            if (message->objectName() != "trustHost" || !submitted || trusted || !yes ||
                !contents.split('\n').contains(fingerprint)) {
                failed = true;
                dialog->reject();
                return;
            }
            trusted = true;
            QTimer::singleShot(0, yes, &QAbstractButton::click);
        } else if (!submitted) {
            auto *address = visible<QLineEdit>(*dialog, "hostEdit");
            auto *port = visible<QSpinBox>(*dialog, "portEdit");
            auto *account = visible<QLineEdit>(*dialog, "userEdit");
            auto *secret = visible<QLineEdit>(*dialog, "passwordEdit");
            auto *reconnect = visible<QCheckBox>(*dialog, "autoReconnect");
            if (!address || !port || !account || !secret || !reconnect ||
                secret->echoMode() != QLineEdit::Password) {
                failed = true;
                dialog->reject();
                return;
            }
            address->setText(direct ? host : QString("127.0.0.1"));
            if (auto *alias = visible<QLineEdit>(*dialog, "aliasEdit"))
                alias->setText(qEnvironmentVariable("EMBWAVE_TEST_ALIAS","Linux · SSH"));
            port->setValue(direct ? 22 : relay.serverPort());
            account->setText(user);
            reconnect->setChecked(true);
            secret->setText(password);
            password.fill(QChar(0));
            submitted = click(*dialog, "connectDevice");
            if (!submitted) {
                failed = true;
                dialog->reject();
            }
        }
    });
    prompts.start(30);
    const auto wait = [&](int ms, auto condition) {
        deadline.setRemainingTime(ms);
        while (!failed && !deadline.hasExpired()) {
            if (condition()) return true;
            QTest::qWait(20);
        }
        return false;
    };
    const auto online = [&] { return window.property("liveOnline").toBool(); };
    const auto session = [&] { return window.property("liveSession").toString(); };
    const auto collector = [&] { return window.property("collectorPid").toInt(); };
    const auto sequence = [&] { return window.property("liveSeq").toULongLong(); };

    stage = "connect and verify host";
    CHECK(click(window, "addDevice"));
    CHECK(wait(35000, [&] { return trusted && online() && sequence() >= 1; }));
    const auto firstSession = session();
    const int firstPid = collector();
    CHECK(!firstSession.isEmpty() && firstPid > 0);
    const int initialConnections = relay.accepted;
    QElapsedTimer steady;
    steady.start();

    stage = "device overview";
    CHECK(click(window, "nav0"));
    CHECK(wait(10000, [&] { return online() && sequence() >= 5; }));
    if (qEnvironmentVariableIsSet("EMBWAVE_TEST_FULL_WINDOW"))
        CHECK(wait(72000, [&] { return online() && sequence() >= 62; }));
    auto *fleet = visible<QTableWidget>(window, "fleet");
    auto *overview = visible<QWidget>(window, "liveNetwork");
    CHECK(fleet && fleet->rowCount() == 1 && overview);
    CHECK(fleet->item(0, 1) && !fleet->item(0, 1)->text().isEmpty());
    CHECK(fleet->item(0, 2) && fleet->item(0, 2)->text().endsWith('%'));
    CHECK(fleet->item(0, 3) && fleet->item(0, 3)->text().contains("GB"));
    CHECK(overview->accessibleDescription().contains("TX") &&
          overview->accessibleDescription().contains("RX") &&
          overview->accessibleDescription().contains("B/s"));
    CHECK(capture("live-overview.png"));

    stage = "process list";
    CHECK(click(window, "nav1"));
    CHECK(wait(3000, [&] { return visible<QLineEdit>(window, "processSearch"); }));
    auto *search = visible<QLineEdit>(window, "processSearch");
    auto *table = visible<QTableView>(window, "processTable");
    auto *name = visible<QLabel>(window, "processName");
    auto *state = visible<QLabel>(window, "processState");
    CHECK(table && name && state);
    search->setText(QString::number(firstPid));
    auto *model = table->model();
    int row = -1;
    for (int i = 0; i < model->rowCount(); ++i)
        if (model->index(i, 1).data().toInt() == firstPid) { row = i; break; }
    CHECK(row >= 0);
    table->selectRow(row);
    CHECK(name->text().startsWith("embwave") && state->text().contains(QString::number(firstPid)));
    CHECK(model->index(row, 3).data().toString().endsWith('%'));
    CHECK(model->index(row, 4).data().toString().endsWith("MiB"));
    search->clear();
    table->scrollTo(table->currentIndex());
    CHECK(capture("live-processes.png"));

    stage = "dashboard";
    CHECK(click(window, "nav2"));
    CHECK(wait(3000, [&] { return visible<QWidget>(window, "dashboardNetwork"); }));
    auto *network = visible<QWidget>(window, "dashboardNetwork");
    auto *cpu = visible<QWidget>(window, "dashboardCpuLeft");
    CHECK(network->accessibleDescription().contains("B/s"));
    CHECK(cpu && cpu->accessibleName().contains(QString::number(firstPid)) &&
          cpu->accessibleDescription().endsWith('%'));
    CHECK(capture("live-dashboard.png"));

    stage = "heartbeat";
    CHECK(wait(23000, [&] {
        if (!online() || session() != firstSession || relay.accepted != initialConnections) failed = true;
        return !failed && steady.elapsed() >= 16500 && sequence() >= 17;
    }));
    qInfo("PASS: live overview, process table, dashboard and heartbeat");

    if (!direct) {
        stage = "transport loss";
        relay.cut();
        CHECK(wait(9500, [&] { return !online(); }));
        stage = "automatic reconnect";
        CHECK(wait(35000, [&] {
            return online() && sequence() >= 2 && session() != firstSession &&
                   !session().isEmpty() && collector() > 0 && collector() != firstPid;
        }));
        CHECK(relay.accepted > initialConnections);
        CHECK(cpu->accessibleName().contains(QString::number(collector())));
        CHECK(cpu->accessibleDescription().endsWith('%'));
        qInfo("PASS: relay loss recovered with a new session and collector");
    }

    stage = "manual disconnect";
    CHECK(click(window, "nav0"));
    CHECK(wait(3000, [&] { return visible<QTableWidget>(window, "fleet"); }));
    const int beforeStop = relay.accepted;
    CHECK(click(window, "disconnectLive"));
    CHECK(wait(12000, [&] {
        return !online() && window.property("connectionState").toString() == "已断开" && relay.idle();
    }));
    QElapsedTimer quiet;
    quiet.start();
    CHECK(wait(5000, [&] {
        if (online() || relay.accepted != beforeStop) failed = true;
        return !failed && quiet.elapsed() >= 3300;
    }));
    qInfo("PASS: explicit disconnect remained offline");
    window.close();
    stage = "device profile";
    QSettings saved(QSettings::IniFormat,QSettings::UserScope,"EmbWave","desktop");
    CHECK(saved.value("devices/size").toInt()==1);
    CHECK(saved.value("devices/1/user").toString()==user);
    const QStringList allowed{"dark","devices/size","devices/1/host","devices/1/port",
                              "devices/1/alias","devices/1/dir","devices/1/user",
                              "devices/1/interface","devices/1/reconnect","devices/1/key"};
    int pins = 0;
    for (const auto &key : saved.allKeys()) {
        if (key.startsWith("trustedHosts/")) {
            ++pins;
            CHECK(saved.value(key).toString()==fingerprint);
        } else CHECK(allowed.contains(key));
    }
    CHECK(pins == 1);
    monitor::Window reopened;
    reopened.show();
    QTest::qWait(100);
    CHECK(reopened.property("connectionState").toString()=="未连接");
    CHECK(!reopened.property("liveOnline").toBool() && relay.accepted == beforeStop);
    CHECK(visible<QPushButton>(reopened, "disconnectLive"));
    qInfo("PASS: device profile and host trust restored without credentials");
    return 0;
}
