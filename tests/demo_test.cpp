#include "monitor.h"

#include <QDebug>
#include <cmath>

// Keep checks active for release builds too.
#define CHECK(expr) do { if (!(expr)) { qCritical() << __LINE__ << #expr; return 1; } } while (false)

int main() {
    monitor::DemoSource source;
    const auto initial = source.snapshot();
    CHECK(initial.devices.size() == 3);
    const auto &orin = initial.devices.first();
    CHECK(orin.corePeaks.size() == 12);
    CHECK(orin.txHistory.size() == 61);
    CHECK(orin.txHistory.last() == 374.8);
    CHECK(orin.txHistory[40] < 300 && initial.devices[2].rxHistory[40] < 300);
    CHECK(orin.processes.first().cpuHistory[40] > 99);
    CHECK(orin.processes.last().exited);
    const auto previous = orin.processes.last();

    for (int i = 0; i < 5; ++i)
        source.advance();
    const auto &board = source.snapshot().devices.first();
    const auto active = board.processes.last();
    CHECK(active.pid == previous.pid && active.started != previous.started);
    CHECK(!active.exited && active.fresh);
    CHECK(std::isnan(active.cpuHistory[59]) && std::isfinite(active.cpuHistory[60]));
    CHECK(board.events.first().contains(QStringLiteral("已启动")));

    const auto events = board.events;
    source.setOnline(0, false);
    for (int i = 0; i < 15; ++i)
        source.advance();
    CHECK(!board.online && board.events == events);
    CHECK(std::isnan(board.cpuHistory.last()) && std::isnan(board.processes.last().cpuHistory.last()));
    CHECK(std::isfinite(source.snapshot().devices[1].cpuHistory.last()));
    CHECK(!board.processes.last().exited);
    source.setOnline(0, true);
    source.advance();
    CHECK(std::isfinite(board.txHistory.last()) && std::isnan(board.txHistory[59]));
    CHECK(board.events == events);
    for (int i = 0; i < 11; ++i)
        source.advance();
    CHECK(board.processes.last().exited);
    CHECK(board.events.first().contains(QStringLiteral("已退出")));
    const auto stopped = board.processes.last();
    source.advance();
    CHECK(stopped.cpuHistory.last() == board.processes.last().cpuHistory.last());

    for (int i = 0; i < 60; ++i)
        source.advance();
    for (const auto &p : board.processes)
        CHECK(p.pid != stopped.pid || p.started != stopped.started);

    for (int i = 0; i < 1200; ++i)
        source.advance();
    for (const auto &device : source.snapshot().devices) {
        CHECK(device.processes.size() <= 17 && device.events.size() <= 32);
        CHECK(device.rxHistory.size() == 61 && device.cpuHistory.size() == 61);
        for (const auto &p : device.processes) {
            CHECK(p.started <= source.snapshot().seconds);
            CHECK(p.cpuHistory.size() == 61 && p.rssHistory.size() == 61);
        }
    }
    return 0;
}
