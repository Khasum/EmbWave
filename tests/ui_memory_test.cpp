#include "widgets.h"

#include <QApplication>
#include <QComboBox>
#include <QElapsedTimer>
#include <QLineEdit>
#include <QPushButton>
#include <QStackedWidget>
#include <QTreeWidget>
#include <cstdio>
#ifdef Q_OS_WIN
#include <windows.h>
#include <psapi.h>
#endif

using namespace monitor;
#define CHECK(expr) do { if (!(expr)) { qCritical() << #expr << "failed at line" << __LINE__; return 1; } } while (false)

namespace {
// Two live-shaped devices without SSH, collectors, filesystem writes or timers.
// Simulate a full minute of process turnover between visits to the editor.
Snapshot workload() {
    Snapshot snapshot = DemoSource().snapshot();
    snapshot.devices.resize(2);
    for (int i = 0; i < 2; ++i) {
        auto &d = snapshot.devices[i];
        d.live = d.online = true;
        d.dashboardId = QString::number(i);
        d.processes.clear();
        d.processCount = i ? 50 : 500;
        d.collectorPid = 1;
        for (int row = 0; row < (i ? 50 : 980); ++row) {
            auto &p = d.processes.emplaceBack();
            p.pid = row + 1;
            p.name = row == 0 ? "collector" : QString("worker-%1").arg(row);
            p.bootId = d.dashboardId;
            p.started = 100;
            p.user = "1000";
            p.threads = 1;
            p.sample(1000, 1, true, row == 0);
            p.exited = row >= 500;
            p.state = p.exited ? "已退出" : "休眠";
        }
    }
    return snapshot;
}

void flush() {
    QApplication::processEvents();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
}

struct Counters {
    qsizetype children, widgets;
    unsigned long gdi = 0, user = 0;
    double privateMiB = 0, workingMiB = 0;
};

Counters readStats(QWidget &root) {
    Counters stat{root.findChildren<QObject *>().size(), QApplication::allWidgets().size()};
#ifdef Q_OS_WIN
    PROCESS_MEMORY_COUNTERS_EX pc{};
    const auto process = GetCurrentProcess();
    if (GetProcessMemoryInfo(process, reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&pc), sizeof(pc))) {
        stat.privateMiB = pc.PrivateUsage / 1048576.;
        stat.workingMiB = pc.WorkingSetSize / 1048576.;
    }
    stat.gdi = GetGuiResources(process, GR_GDIOBJECTS);
    stat.user = GetGuiResources(process, GR_USEROBJECTS);
#endif
    return stat;
}
} // namespace

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    auto data = workload();
    QStackedWidget pages;
    auto *overview = new OverviewPage;
    auto *process = new ProcessPage;
    auto *dashboard = new DashboardPage;
    pages.addWidget(overview);
    pages.addWidget(process);
    pages.addWidget(dashboard);
    dashboard->initialize(data, {});
    pages.setFixedSize(1200, 768);
    pages.show();
    flush();
    auto *edit = dashboard->findChild<QPushButton *>("editDashboard");
    auto *cancel = dashboard->findChild<QPushButton *>("dashboardCancel");
    auto *tree = dashboard->findChild<QTreeWidget *>("metricTree");
    auto *choices = dashboard->findChild<QComboBox *>("chartSource");
    auto *search = dashboard->findChild<QLineEdit *>("metricSearch");
    CHECK(edit && cancel && tree && choices && search);
    const int rounds = qEnvironmentVariable("EMBWAVE_UI_CYCLES", "32").toInt();
    CHECK(rounds >= 20 && rounds <= 5000);
    QElapsedTimer timer;
    timer.start();
    Counters base{};
    const auto mode = qEnvironmentVariable("EMBWAVE_UI_MEMORY_MODE");
    CHECK(mode.isEmpty() || mode == "dashboard" || mode == "process");
    for (int cycle = 1; cycle <= rounds; ++cycle) {
        auto &device = data.devices.first();
        for (int i = 20; i < device.processes.size(); ++i) {
            auto &p = device.processes[i];
            p.started += 60;
            p.pid += 1000;
            p.sample(1000, 1, true, false);
        }
        if (mode != "dashboard") {
            pages.setCurrentWidget(process);
            process->refresh(data, 0);
            flush();
        }
        if (mode != "process") {
            pages.setCurrentWidget(dashboard);
            dashboard->refresh(data);
            edit->click();
            flush();
            CHECK(tree->topLevelItemCount() == 2 && choices->count() > 0);
            if (cycle == 1) {
                // Process groups are lazy. Expansion and search must both
                // expose all three metrics for live processes, never retirees.
                const auto branches = tree->findItems("进程", Qt::MatchExactly | Qt::MatchRecursive);
                CHECK(branches.size() == 2);
                auto *a = branches.front();
                auto *b = branches.back();
                CHECK(a->childCount() == 0 && b->childCount() == 0);
                a->setExpanded(true);
                CHECK(a->childCount() == 500 && a->child(499)->childCount() == 3);
                CHECK(b->childCount() == 0);
                search->setText("worker-49");
                CHECK(b->childCount() == 50 && !b->child(49)->isHidden());
                CHECK(b->child(48)->isHidden());
                search->clear();
                CHECK(!b->child(48)->isHidden());
                a->setExpanded(false);
            }
            cancel->click();
            flush();
            CHECK(!dashboard->property("editing").toBool());
            CHECK(tree->topLevelItemCount() == 0 && choices->count() == 0);
        }
        pages.setCurrentWidget(overview);
        overview->refresh(data, 0);
        flush();
        if (cycle == 10 || cycle == rounds || cycle % 50 == 0) {
            const auto now = readStats(pages);
            std::printf("cycles=%d children=%lld widgets=%lld gdi=%lu user=%lu private_MiB=%.2f working_MiB=%.2f ms=%lld tree=%d choices=%d\n",
                        cycle, static_cast<long long>(now.children), static_cast<long long>(now.widgets),
                        now.gdi, now.user, now.privateMiB, now.workingMiB, static_cast<long long>(timer.elapsed()),
                        tree->topLevelItemCount(), choices->count());
            std::fflush(stdout);
            if (cycle == 10) base = now;
            CHECK(now.children <= base.children + 4 && now.widgets <= base.widgets + 2);
            CHECK(now.gdi <= base.gdi + 8 && now.user <= base.user + 8);
        }
    }
    return 0;
}
