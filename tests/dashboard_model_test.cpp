#include "dashboard_model.h"

#include <QDebug>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <cmath>
#include <limits>

#define CHECK(expr) do { if (!(expr)) { qCritical() << #expr << "failed at" << __LINE__; return 1; } } while (false)

using namespace monitor;
using namespace monitor::dash;

int main() {
    DemoSource demo;
    auto snapshot = demo.snapshot();
    auto book = defaults(snapshot);
    CHECK(book.workspaces.size() == 2);
    CHECK(book.workspaces[0].charts.size() == 3 && book.workspaces[1].charts.size() == 3);
    auto &ws = book.workspaces[0];
    CHECK(fits(ws, ws.charts[0].rect, 0) && !fits(ws, ws.charts[0].rect));
    CHECK(placement(ws) == QRect(0, 10, 6, 5));
    CHECK(!fits(ws, QRect(11, 2, 4, 5)) && !fits(ws, QRect(0, maxRows - 2, 4, 3)));
    CHECK(!fits(ws, QRect(0, 12, 3, 5)) && !fits(ws, QRect(1, 6, 6, 1)));

    const auto metrics = catalog(snapshot);
    CHECK(!metrics.isEmpty() && metrics.first().kind == Kind::Cpu);
    for (const auto &s : metrics) {
        CHECK(!sourceName(s).isEmpty() && !metricName(s.kind).isEmpty());
        CHECK(s.process.pid != 2750); // the retired worker is unavailable
        Source decoded;
        CHECK(decodeMetric(encodeMetric(s), decoded) && s == decoded);
    }
    Source invalid;
    invalid.device = "old";
    CHECK(!decodeMetric("{}", invalid) && invalid.device == "old");
    CHECK(!decodeMetric(QByteArray(100000, ' '), invalid));
    auto conflicting = QJsonDocument::fromJson(encodeMetric(ws.charts[1].sources.first())).object();
    conflicting["collector"] = true;
    CHECK(!decodeMetric(QJsonDocument(conflicting).toJson(), invalid));
    CHECK(compatible(Kind::Tx, Kind::Rx) && compatible(Kind::Core, Kind::Cpu));
    CHECK(!compatible(Kind::Cpu, Kind::ProcessCpu) && compatible(Kind::Rss, Kind::Memory));
    Chart memory;
    const auto &host=snapshot.devices.first();
    const auto &rssTask=host.processes.first();
    CHECK(metrics[1].kind==Kind::Memory);
    memory.sources={metrics[1],forProcess(host,rssTask,Kind::Rss)};
    const auto gb=plot(memory,snapshot);
    CHECK(gb.unit=="GB" && std::abs(gb.lines.last().values.last()*1e9-rssTask.rssMiB*1048576.)<1e-6);
    memory.sources.swapItemsAt(0,1);
    const auto mib=plot(memory,snapshot);
    CHECK(mib.unit=="MiB" && std::abs(mib.lines.last().values.last()*1048576.-host.memoryGB*1e9)<1e-5);
    memory.seconds=600;
    memory.sources.removeLast();
    CHECK(!addError(memory,metrics[1]).isEmpty());
    CHECK(!compatible(Kind::Threads, Kind::Rss));
    Chart cores;
    for (const auto &s : metrics) {
        if (s.kind != Kind::Core) continue;
        if (cores.sources.size() == maxLines) {
            CHECK(!addError(cores, s).isEmpty());
            break;
        }
        CHECK(addError(cores, s).isEmpty());
        cores.sources.append(s);
    }
    const auto corePlot = plot(cores, snapshot);
    CHECK(corePlot.lines.size() == maxLines && corePlot.low == 0 && corePlot.high == 100);
    CHECK(std::isfinite(corePlot.lines.first().values.last()));
    auto &net = ws.charts[0];
    CHECK(!addError(net, net.sources.first()).isEmpty());
    CHECK(!addError(net, metrics.first()).isEmpty());
    CHECK(nextColor(net) != net.sources.first().color);
    for (const auto &layout : book.workspaces) {
        for (const auto &chart : layout.charts) {
            const auto autoPlot = plot(chart, snapshot);
            CHECK(autoPlot.low > 0 && autoPlot.low < autoPlot.high);
            for (const auto &line : autoPlot.lines)
                for (double value : line.values)
                    CHECK(!std::isfinite(value) || (autoPlot.low <= value && value <= autoPlot.high));
        }
    }
    auto label = net.sources.first();
    label.alias = "新别名";
    label.color = violet;
    CHECK(sameSource(label, net.sources.first()));
    CHECK(addError(net, label).contains("已添加"));

    // Long process windows retain the period and leave unavailable time blank.
    auto &process = ws.charts[1];
    process.seconds = 600;
    const auto longPlot = plot(process, snapshot);
    CHECK(longPlot.lines.size() == 1 && longPlot.lines[0].values.size() == 601);
    CHECK(std::isnan(longPlot.lines[0].values[539]) && std::isfinite(longPlot.lines[0].values[540]));
    CHECK(longPlot.lines[0].values.last() == snapshot.devices.first().processes.first().cpu);
    CHECK(longPlot.reading.endsWith('%') && longPlot.lines[0].origin.contains("2831"));
    for (int period : {500, 1000, 2000, 5000}) {
        auto timed = demo.snapshot();
        timed.devices[0].intervalMs = period;
        auto &data = timed.devices[0].processes[0].cpuHistory;
        const int count = 600000 / period + 1;
        data.resize(count);
        for (int i = 0; i < count; ++i) data[i] = i;
        auto chart = process;
        for (int seconds : {10, 30, 60, 600}) {
            chart.seconds = seconds;
            const auto cropped = plot(chart, timed).lines.first().values;
            CHECK(cropped.size() == 1000 * seconds / period + 1);
            CHECK(cropped.first() == count - cropped.size() && cropped.last() == count - 1);
        }
    }
    auto &task = snapshot.devices.first().processes.first();
    task.sample(1000, 1, true, true);
    CHECK(std::isfinite(plot(process, snapshot).lines[0].values[539]));
    task.finish(snapshot.devices.first().lastSample, "已退出");
    CHECK(plot(process, snapshot).reading == "已退出");
    task.started += 1;
    task.exited = false;
    CHECK(plot(process, snapshot).reading == "待匹配");
    task.started -= 1;
    task.bootId = "different-boot";
    CHECK(plot(process, snapshot).reading == "待匹配");
    task.uncertain = true;
    CHECK(!catalog(snapshot).contains(forProcess(snapshot.devices.first(), task, Kind::ProcessCpu)));

    // Mixed-rate network overlays keep separate time axes and a single shared
    // decimal unit. An old offline peak cannot drive that unit or autoscale.
    auto live = demo.snapshot();
    for (auto &d : live.devices) {
        d.live = true;
        d.dashboardId = "profile-" + d.name;
        d.collectorPid = d.processes.first().pid;
    }
    auto &a = live.devices[0];
    auto &b = live.devices[1];
    auto liveBook = defaults(live);
    auto &traffic = liveBook.workspaces[0].charts[0];
    CHECK(traffic.sources.size() == 2);
    b.intervalMs = 500;
    b.rx = 0.25;
    b.rxHistory.fill(b.rx, 121);
    b.displayAge = 0.75;
    traffic.seconds = 30;
    traffic.unit = "Mbit/s";
    auto graph = plot(traffic, live);
    CHECK(graph.lines.size() == 2 && graph.unit == traffic.unit);
    CHECK(graph.lines[0].values.size() == 31 && graph.lines[1].values.size() == 61);
    CHECK(graph.lines[0].values.last() == a.tx * 8 && graph.lines[1].values.last() == 2);
    CHECK(graph.lines[1].ageSeconds == 0.75 && std::isnan(graph.lines[1].values[1]));
    CHECK(graph.lines[1].values[2] == 2 && graph.lines[1].label.contains("Mbit/s"));
    traffic.seconds = 10;
    traffic.unit.clear();
    a.online = false;
    a.displayAge = 11;
    graph = plot(traffic, live);
    CHECK(graph.lines[0].label.contains("离线") && std::isnan(graph.lines[0].values.last()));
    CHECK(graph.unit == "kB/s" && graph.lines[1].values.size() == 21 && graph.lines[1].values.last() == 250);
    traffic.automatic = false;
    traffic.low = -1;
    traffic.high = 2;
    graph = plot(traffic, live);
    CHECK(graph.low == -1 && graph.high == 2 && graph.unit == "MB/s");
    CHECK(graph.lines[1].values.last() == 0.25);

    // Pin a specific interface, then change the overview and reorder devices.
    traffic.sources[0].object = "eth0";
    a.online = true;
    a.name = "renamed";
    a.displayAge = 0;
    selectInterface(a, "lo");
    graph = plot(traffic, live);
    CHECK(graph.lines[0].values.last() == a.networks["eth0"].tx.rate);
    CHECK(graph.lines[0].label.contains("renamed") && graph.lines[0].origin.contains("eth0"));
    a.interfaces.removeAll("eth0");
    CHECK(plot(traffic, live).lines[0].label.contains("接口不可用"));
    CHECK(liveBook.workspaces[0].charts[1].sources[0].collector);
    auto collector = forProcess(a, a.processes.first(), Kind::ProcessCpu);
    CHECK(collector.path.isEmpty() && !collector.collector);
    live.devices.swapItemsAt(0, 1);
    CHECK(plot(traffic, live).lines[1].values.last() == 0.25);
    live.devices.removeAt(1);
    CHECK(plot(traffic, live).lines[0].label.contains("待匹配"));
    CHECK(plot(traffic, live).lines[1].values.last() == 0.25);

    QTemporaryDir dir;
    CHECK(dir.isValid());
    const auto path = dir.filePath("仪表盘/workspaces.json");
    Book loaded;
    QString error;
    CHECK(!load(path, loaded, error) && error.isEmpty());
    CHECK(save(path, liveBook, error) && load(path, loaded, error) && loaded == liveBook);
    CHECK(save(path, Book{}, error) && load(path, loaded, error) && loaded == Book{});
    Device empty;
    empty.dashboardId = "offline-profile";
    empty.live = true;
    empty.online = false;
    const auto offline = defaults({0, {empty}});
    CHECK(save(path, offline, error) && load(path, loaded, error) && loaded == offline);
    book.active = 1;
    book.workspaces.append(Workspace{"空白工作区", {}});
    auto &edited = book.workspaces[0].charts[1];
    edited.legend = false;
    edited.grid = false;
    edited.sources[0].process.started = std::numeric_limits<qint64>::max();
    edited.sources[0].color = QColor("#ca508b");
    CHECK(save(path, book, error) && load(path, loaded, error) && loaded == book);
    QFile input(path);
    CHECK(input.open(QIODevice::ReadOnly));
    const auto bytes = input.readAll();
    input.close();
    CHECK(!bytes.contains("password") && !bytes.contains("privateKey") && !bytes.contains("History"));
    CHECK(bytes.contains("9223372036854775807"));

    // Invalid drafts never replace a valid file. Bad documents likewise
    // must not partially replace the caller's current in-memory copy.
    auto rejected = [&](auto mutate) {
        auto bad = book;
        mutate(bad);
        return !save(path, bad, error) && !error.isEmpty();
    };
    CHECK(rejected([](Book &b) { b.active = -1; }));
    CHECK(rejected([](Book &b) { b.workspaces[1].name = b.workspaces[0].name; }));
    CHECK(rejected([](Book &b) { b.workspaces[0].charts[1].rect.moveTo(0, 0); }));
    CHECK(rejected([](Book &b) { b.workspaces[0].charts[0].seconds = 600; }));
    CHECK(rejected([](Book &b) { b.workspaces[0].charts[0].sources.clear(); }));
    CHECK(rejected([](Book &b) { b.workspaces[0].charts[1].sources[0].process.pid = 0; }));
    CHECK(rejected([](Book &b) { b.workspaces[0].charts[1].sources[0].kind = Kind(-1); }));
    CHECK(rejected([](Book &b) {
        auto &c = b.workspaces[0].charts[0];
        c.automatic = false;
        c.low = c.high;
    }));
    CHECK(rejected([](Book &b) {
        auto &c = b.workspaces[0].charts[0];
        c.sources[0] = c.sources[1];
    }));
    CHECK(load(path, loaded, error) && loaded == book);
    CHECK(!save(path + "/nested.json", book, error));
    CHECK(load(path, loaded, error) && loaded == book);
    auto badDocument = [&](QByteArray data) {
        if (!input.open(QIODevice::WriteOnly) || input.write(data) != data.size()) return false;
        input.close();
        return !load(path, loaded, error) && !error.isEmpty() && loaded == book;
    };
    CHECK(badDocument("{"));
    auto future = QJsonDocument::fromJson(bytes).object();
    future["version"] = 99;
    CHECK(badDocument(QJsonDocument(future).toJson()));
    CHECK(badDocument(QByteArray(bytes).replace("\"width\": 12", "\"width\": 2147483647")));
    CHECK(badDocument(QByteArray(bytes).replace("process.cpu", "unknown")));
    CHECK(badDocument(QByteArray(bytes).replace("9223372036854775807", "9223372036854775808")));
    CHECK(badDocument(QByteArray(bytes).replace("\"grid\": true", "\"grid\": 1")));
    return 0;
}
