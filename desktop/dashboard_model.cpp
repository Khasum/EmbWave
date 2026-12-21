#include "dashboard_model.h"
#include "network_scale.h"
#include "sample_period.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <utility>

namespace monitor::dash {

bool processKind(Kind kind) {
    return kind == Kind::ProcessCpu || kind == Kind::Rss || kind == Kind::Threads;
}

bool networkKind(Kind kind) { return kind == Kind::Tx || kind == Kind::Rx; }

QString deviceId(const Device &device) {
    if (!device.dashboardId.isEmpty()) return device.dashboardId;
    return device.bootId.isEmpty() ? device.name : device.bootId;
}

bool sameSource(const Source &a, const Source &b) {
    if (a.kind != b.kind || a.device != b.device) return false;
    if (!processKind(a.kind)) return a.object == b.object;
    // Names and executable paths can change during the life of a process.
    return a.collector == b.collector && (a.collector || a.process == b.process);
}

bool compatible(Kind a, Kind b) {
    const auto systemCpu = [](Kind k) { return k == Kind::Cpu || k == Kind::Core; };
    const auto memory = [](Kind k) { return k == Kind::Memory || k == Kind::Rss; };
    return a == b || (networkKind(a) && networkKind(b)) || (systemCpu(a) && systemCpu(b)) ||
           (memory(a) && memory(b));
}

// The first curve defines the axis. The model uses decimal GB for system
// memory and binary MiB for RSS. Convert before ranging, painting and hover.
double scaleTo(Kind from, Kind to) {
    if (from==Kind::Rss && to==Kind::Memory) return 1048576. / 1e9;
    if (from==Kind::Memory && to==Kind::Rss) return 1e9 / 1048576.;
    return 1.;
}

QString metricName(Kind kind) {
    switch (kind) {
    case Kind::Tx: return "发送 TX";
    case Kind::Rx: return "接收 RX";
    case Kind::Cpu: return "整机 CPU";
    case Kind::Core: return "分核 CPU";
    case Kind::Memory: return "已用内存";
    case Kind::ProcessCpu: return "进程 CPU";
    case Kind::Rss: return "RSS";
    case Kind::Threads: return "线程数";
    }
    return {};
}

QString sourceName(const Source &source) {
    const auto &s = source;
    QStringList parts{s.alias.isEmpty() ? s.device : s.alias};
    if (processKind(s.kind)) {
        if (s.collector) parts << "采集器";
        else parts << s.object + " · " + QString::number(s.process.pid);
    } else if (!s.object.isEmpty()) parts << s.object;
    else if (networkKind(s.kind)) parts << "当前网卡";
    parts << metricName(s.kind);
    return parts.join(" / ");
}

QString addError(const Chart &chart, const Source &source) {
    for (const auto &current : chart.sources) {
        if (sameSource(current, source)) return "该指标已添加";
        if (!compatible(current.kind, source.kind)) return "单位或统计口径不同，请新建图表";
    }
    if (chart.seconds == 600 && !processKind(source.kind)) return "仅进程指标支持 10 分钟历史";
    if (chart.sources.size() >= maxLines) return QString("每张图最多 %1 条曲线").arg(maxLines);
    return {};
}

QColor nextColor(const Chart &chart) {
    const std::array colors{teal, amber, blue, violet, QColor("#fc7584"), QColor("#81ce67")};
    for (const auto &color : colors)
        if (std::none_of(chart.sources.cbegin(), chart.sources.cend(),
                         [&](const Source &s){return s.color == color;})) return color;
    return colors[chart.sources.size() % colors.size()];
}

namespace {

Source fromDevice(const Device &d, Kind kind, const QString &object = {}) {
    Source s;
    s.device = deviceId(d);
    s.alias = d.name;
    s.kind = kind;
    s.object = object;
    return s;
}

ProcessKey key(const Device &d, const Process &p) {
    auto result = p.key();
    if (result.bootId.isEmpty()) result.bootId = d.bootId.isEmpty() ? d.sessionId : d.bootId;
    return result;
}

} // namespace

Source forProcess(const Device &d, const Process &p, Kind kind) {
    auto s = fromDevice(d, kind, p.name);
    s.process = key(d, p);
    // An explicit instance never becomes the auto-follow collector role.
    // The collector's temporary deployment path must not enter a layout.
    if (p.pid != d.collectorPid && !p.path.endsWith("/embwave-collector")) s.path = p.path;
    return s;
}

QList<Source> catalog(const Snapshot &snapshot) {
    QList<Source> result;
    for (const auto &d : snapshot.devices) {
        result << fromDevice(d, Kind::Cpu) << fromDevice(d, Kind::Memory);
        for (const auto &nic : d.interfaces)
            result << fromDevice(d, Kind::Tx, nic) << fromDevice(d, Kind::Rx, nic);
        for (const auto &core : d.coreNames)
            result << fromDevice(d, Kind::Core, core);
        if (!d.online) continue;
        for (const auto &p : d.processes) {
            if (p.uncertain || p.exited) continue;
            for (auto kind : {Kind::ProcessCpu, Kind::Rss, Kind::Threads})
                result << forProcess(d, p, kind);
        }
    }
    return result;
}

namespace {

// A chart has one time span. Keep each source's cadence, including the
// endpoint samples, and pad unavailable history instead of stretching it.
QVector<double> window(const QVector<double> &values, int ms, int seconds, double age) {
    if (values.isEmpty() || !validInterval(ms)) return {};
    const int size = seconds * 1000 / ms + 1;
    const int expired = std::clamp(int(std::ceil(age * 1000 / ms)), 0, size);
    const auto n = std::min<qsizetype>(values.size(), size - expired);
    if (n == size) return values.last(n);
    QVector<double> result(size, missingReading);
    std::copy(values.cend() - n, values.cend(), result.end() - n);
    return result;
}

struct Reading {
    QString origin, status;
    double value = missingReading, age = 0;
    QVector<double> values;
};

Reading readSource(Source s, const Snapshot &snapshot, int seconds) {
    Reading out;
    const auto found = std::find_if(snapshot.devices.cbegin(), snapshot.devices.cend(),
                                   [&](const Device &d) { return deviceId(d) == s.device; });
    if (found == snapshot.devices.cend()) {
        out.origin = networkKind(s.kind) ? (s.kind == Kind::Tx ? "TX" : "RX") : sourceName(s);
        out.status = "待匹配";
        return out;
    }
    const auto &d = *found;
    s.alias = d.name;
    out.age = std::isfinite(d.displayAge) ? std::clamp(d.displayAge, 0., 605.) : 605.;
    const QVector<double> *values = nullptr;
    if (networkKind(s.kind)) {
        const bool tx = s.kind == Kind::Tx;
        if (s.object.isEmpty()) s.object = d.interfaceName;
        if (!d.interfaces.contains(s.object)) out.status = "接口不可用";
        if (s.object == d.interfaceName) {
            values = tx ? &d.txHistory : &d.rxHistory;
            out.value = tx ? d.tx : d.rx;
        } else {
            // Vanished NICs can still carry valid, time-aligned history.
            const auto nic = d.networks.constFind(s.object);
            if (nic != d.networks.cend()) {
                const auto &counter = tx ? nic->tx : nic->rx;
                values = &counter.history;
                out.value = counter.rate;
            } else out.status = "接口不可用";
        }
    } else if (processKind(s.kind)) {
        const auto it = std::find_if(d.processes.cbegin(), d.processes.cend(), [&](const Process &p) {
            return s.collector ? p.pid == d.collectorPid && !p.exited
                               : p.pid == s.process.pid && key(d, p) == s.process;
        });
        if (it == d.processes.cend()) {
            out.status = s.collector ? "等待采样" : "待匹配";
        } else {
            const auto &p = *it;
            s.object = p.name;
            s.collector = false;
            s.process = key(d, p);
            if (p.exited) {
                out.status = "已退出";
                // Retired process histories stop at their last actual sample,
                // whereas the device timeline keeps moving forward.
                if (p.lastSeen.isValid() && d.lastSample.isValid()) {
                    const double elapsed = p.lastSeen.msecsTo(d.lastSample) / 1000.;
                    out.age += std::clamp(elapsed, 0., 605.);
                    if (!d.online && d.live) out.age += d.intervalMs / 1000.;
                }
            } else if (p.uncertain) out.status = "未知";
            if (s.kind == Kind::ProcessCpu) {
                values = &p.cpuHistory;
                out.value = p.cpu;
            } else if (s.kind == Kind::Rss) {
                values = &p.rssHistory;
                out.value = p.rssMiB;
            } else {
                values = &p.threadHistory;
                out.value = p.threads;
            }
        }
    } else if (s.kind == Kind::Core) {
        const auto i = d.coreNames.indexOf(s.object);
        const auto history = d.coreHistories.constFind(s.object);
        if (i < 0 || history == d.coreHistories.cend()) out.status = "核心不可用";
        else {
            values = &history.value();
            out.value = d.coreCurrent.value(i, missingReading);
        }
    } else if (s.kind == Kind::Cpu) {
        values = &d.cpuHistory;
        out.value = d.cpu;
    } else {
        values = &d.memoryHistory;
        out.value = d.memoryGB;
    }
    if (!d.online) out.status = "离线";
    if (out.status.isEmpty() && !std::isfinite(out.value)) out.status = "—";
    if (values) out.values = window(*values, d.intervalMs, seconds, out.age);
    out.origin = sourceName(s);
    return out;
}

// Four major divisions, rounded to a decimal tick. Reserve at least 20%
// of the peak as a visible range so tiny fluctuations stay in proportion.
void autoRange(Plot &out, Kind kind, double trough, double peak) {
    if (kind == Kind::Cpu || kind == Kind::Core) return;
    if (peak <= 0) {
        out.high = kind == Kind::Threads ? 4 : kind == Kind::ProcessCpu ? 5 : 1;
        return;
    }
    const double span = std::max(peak - trough, 0.2 * peak);
    const bool integralTicks = kind == Kind::Threads || kind == Kind::ProcessCpu;
    const double tick = std::max(span / 3, integralTicks ? 1. : 1.e-12);
    const double precision = std::pow(10., std::floor(std::log10(tick)));
    const double step = std::ceil(tick / precision) * precision;
    const double center = trough + (peak - trough) / 2;
    out.low = std::max(0., std::round((center - 2 * step) / precision) * precision);
    out.high = out.low + 4 * step;
}

} // namespace

Plot plot(const Chart &chart, const Snapshot &snapshot) {
    Plot out;
    if (chart.sources.isEmpty()) return out;
    const auto kind = chart.sources.first().kind;
    const bool net = networkKind(kind);
    const auto seconds = std::clamp(chart.seconds, 10, 600);
    QList<Reading> samples;
    double trough = std::numeric_limits<double>::infinity(), peak = 0;
    for (const auto &s : chart.sources) {
        auto &sample = samples.emplaceBack(readSource(s, snapshot, seconds));
        const double factor=scaleTo(s.kind,kind);
        if (factor!=1.) {
            sample.value*=factor;
            for (double &value:sample.values) value*=factor;
        }
        for (double v : std::as_const(sample.values)) {
            if (!std::isfinite(v)) continue;
            trough = std::min(trough, v);
            peak = std::max(peak, v);
        }
    }
    // A manual Y axis must keep the same physical meaning when traffic falls.
    const NetworkScale scale(peak, chart.unit.isEmpty() && !chart.automatic ? "MB/s" : chart.unit);
    if (net) out.unit = scale.unit;
    else if (kind == Kind::Threads) out.unit = "个";
    else if (kind == Kind::Memory) out.unit = "GB";
    else if (kind == Kind::Rss) out.unit = "MiB";
    else out.unit = "%";
    if (!chart.automatic && chart.high > chart.low) {
        out.low = chart.low;
        out.high = chart.high;
    } else {
        const auto factor = net ? scale.factor : 1.;
        autoRange(out, kind, trough * factor, peak * factor);
    }
    for (int i = 0; i < samples.size(); ++i) {
        auto &r = samples[i];
        QString value = r.status;
        if (value.isEmpty()) {
            if (net) value = scale.rate(r.value);
            else if (kind == Kind::Threads) value = QString::number(r.value, 'f', 0) + " 个";
            else if (out.unit == "%") value = QString::number(r.value, 'f', 1) + "%";
            else value = QString::number(r.value, 'f', kind == Kind::Rss ? 1 : 2) + " " + out.unit;
        }
        if (net && scale.factor != 1) for (auto &v : r.values) v *= scale.factor;
        out.lines.append({r.origin + "   " + value, chart.sources.at(i).color,
                          std::move(r.values), r.age, r.origin});
        if (samples.size() == 1) out.reading = value;
    }
    return out;
}

Book defaults(const Snapshot &snapshot) {
    Book book;
    if (snapshot.devices.isEmpty()) return book;
    const auto &a = snapshot.devices.first();
    const bool multiple = snapshot.devices.size() > 1;
    const auto &b = multiple ? snapshot.devices.at(1) : a;
    const auto &receiver = a.live ? b : snapshot.devices.last();
    const auto network = [](const Device &d, Kind kind) {
        // Keep the unedited template on the selected device interface.
        return fromDevice(d, kind, d.live ? QString() : d.interfaceName);
    };
    const auto makeChart = [](const QString &title, QRect rect, QList<Source> sources) {
        Chart c;
        c.title = title;
        c.rect = rect;
        for (auto &s : sources) {
            s.color = nextColor(c);
            c.sources.append(std::move(s));
        }
        if (c.sources.size() == 1 && rect.y() > 0)
            c.sources[0].color = rect.x() ? violet : blue;
        return c;
    };
    const QRect top(0, 0, 12, 5), left(0, 5, 6, 5), right(6, 5, 6, 5);
    auto &first = book.workspaces.emplaceBack();
    first.name = a.live ? "实时监控" : "ADC 转发联调";
    first.charts << makeChart("网卡吞吐量", top, {network(a, Kind::Tx), network(receiver, Kind::Rx)});
    if (a.live) {
        const auto collector = [](const Device &d, Kind kind) {
            auto s = fromDevice(d, kind);
            s.collector = true;
            return s;
        };
        first.charts << makeChart("采集器 CPU", left, {collector(a, Kind::ProcessCpu)})
                     << (multiple ? makeChart("采集器 CPU", right, {collector(b, Kind::ProcessCpu)})
                                  : makeChart("整机 CPU", right, {fromDevice(a, Kind::Cpu)}));
        auto &second = book.workspaces.emplaceBack();
        second.name = "进程联调";
        const auto compare = [&](Kind kind) {
            QList<Source> sources{collector(a, kind)};
            if (multiple) sources << collector(b, kind);
            return sources;
        };
        second.charts << makeChart("采集器 CPU", top, compare(Kind::ProcessCpu))
                      << makeChart("采集器 RSS", left, compare(Kind::Rss))
                      << makeChart("采集器线程数", right, compare(Kind::Threads));
    } else {
        // Match the two demo scenarios. The legend supplies the device and
        // process identity, so chart titles remain independent of aliases.
        if (a.processes.size() >= 2) {
            first.charts << makeChart("转发进程 CPU", left, {forProcess(a, a.processes.first(), Kind::ProcessCpu)})
                         << makeChart("发送进程 CPU", right, {forProcess(a, a.processes.at(1), Kind::ProcessCpu)});
        }
        auto &second = book.workspaces.emplaceBack();
        second.name = "雷达点云";
        second.charts << makeChart("点云接收速率", top, {network(b, Kind::Rx)});
        if (!b.processes.isEmpty()) {
            second.charts << makeChart("雷达进程 CPU", left, {forProcess(b, b.processes.first(), Kind::ProcessCpu)})
                          << makeChart("雷达进程 RSS", right, {forProcess(b, b.processes.first(), Kind::Rss)});
        }
    }
    return book;
}

namespace {

// Only persist the declarative layout and source identity. No snapshots,
// account details, control commands, authentication or deployment settings.
constexpr int formatVersion = 1;
constexpr qint64 maxBytes = 8 * 1024 * 1024;
constexpr int maxMetricBytes = 32 * 1024;
const QStringList kindNames{"net.tx", "net.rx", "cpu.total", "cpu.core", "memory.used",
                            "process.cpu", "process.rss", "process.threads"};

bool textOk(const QString &s, int max) {
    return s.size() <= max && !s.contains(QChar::Null) && !s.contains('\n') && !s.contains('\r');
}

bool validSource(const Source &s) {
    if (!textOk(s.device, 256) || s.device.isEmpty() || !textOk(s.alias, 1024) ||
        !textOk(s.object, 256) || !textOk(s.path, 4096) ||
        !s.color.isValid() || s.color.alpha() == 0 || int(s.kind) < 0 || int(s.kind) >= kindNames.size()) return false;
    if (processKind(s.kind) && !s.collector) {
        return s.process.pid > 0 && s.process.started >= 0 && !s.process.bootId.isEmpty() &&
               textOk(s.process.bootId, 128);
    }
    if (!s.path.isEmpty() || s.process != ProcessKey{}) return false;
    if (s.collector) return processKind(s.kind);
    if (s.kind == Kind::Core) return !s.object.isEmpty();
    return networkKind(s.kind) || s.object.isEmpty();
}

QJsonObject sourceObject(const Source &s) {
    QJsonObject obj{{"kind", kindNames.at(int(s.kind))}, {"device", s.device}, {"alias", s.alias},
                    {"object", s.object}, {"color", s.color.name(QColor::HexArgb)}};
    if (processKind(s.kind)) {
        obj["collector"] = s.collector;
        if (!s.collector) {
            obj["pid"] = s.process.pid;
            obj["boot"] = s.process.bootId;
            // Do not lose integer precision in readers using IEEE-754 numbers.
            obj["startTicks"] = QString::number(s.process.started);
            obj["path"] = s.path;
        }
    }
    return obj;
}

bool parseSource(const QJsonObject &obj, Source &s) {
    const auto index = kindNames.indexOf(obj["kind"].toString());
    if (index < 0 || !obj["alias"].isString() || !obj["object"].isString()) return false;
    s.kind = Kind(index);
    s.device = obj["device"].toString();
    s.alias = obj["alias"].toString();
    s.object = obj["object"].toString();
    const auto color = obj["color"].toString();
    if (color.size() != 9 || !color.startsWith('#')) return false;
    s.color = QColor::fromString(color);
    if (processKind(s.kind)) {
        if (!obj["collector"].isBool()) return false;
        s.collector = obj["collector"].toBool();
        if (!s.collector) {
            s.process.pid = obj["pid"].toInt();
            s.process.bootId = obj["boot"].toString();
            const auto ticks = obj["startTicks"].toString();
            bool ok = false;
            s.process.started = ticks.toLongLong(&ok);
            if (!ok || ticks != QString::number(s.process.started) || !obj["path"].isString()) return false;
            s.path = obj["path"].toString();
        }
    }
    // Reject contradictory identities, e.g. an instance key with the
    // auto-follow flag. Each v1 variant has an explicit set of fields.
    const int fields = !processKind(s.kind) ? 5 : s.collector ? 6 : 10;
    return obj.size() == fields && validSource(s);
}

QString validationError(const Book &book) {
    if (book.workspaces.size() > maxWorkspaces || book.active < 0 ||
        (book.workspaces.isEmpty() ? book.active != 0 : book.active >= book.workspaces.size()))
        return "工作区数量或当前索引无效";
    QSet<QString> names;
    for (const auto &w : book.workspaces) {
        const auto name = w.name.trimmed().toCaseFolded();
        if (name.isEmpty() || names.contains(name) || !textOk(w.name, 64)) return "工作区名称为空、过长或重复";
        names.insert(name);
        if (w.charts.size() > maxCharts) return "工作区内图表过多";
        for (int i = 0; i < w.charts.size(); ++i) {
            const auto &c = w.charts.at(i);
            if (!fits(w, c.rect, i)) return "图表布局越界或重叠";
            if (c.title.trimmed().isEmpty() || !textOk(c.title, 64)) return "图表标题应为 1 至 64 个字符";
            if (!std::isfinite(c.low) || !std::isfinite(c.high) || std::abs(c.low) > 1e12 ||
                std::abs(c.high) > 1e12 || (!c.automatic && c.low >= c.high)) return "纵轴范围无效";
            if (c.seconds != 10 && c.seconds != 30 && c.seconds != 60 && c.seconds != 600)
                return "时间窗口无效";
            if (c.sources.isEmpty()) return "图表至少需要一个数据源";
            if (!c.unit.isEmpty() && (!networkKind(c.sources.first().kind) ||
                (c.unit != "MB/s" && c.unit != "Mbit/s"))) return "图表单位无效";
            Chart checked;
            checked.seconds = c.seconds;
            for (const auto &s : c.sources) {
                if (!validSource(s)) return "指标来源或颜色无效";
                const auto error = addError(checked, s);
                if (!error.isEmpty()) return error;
                checked.sources << s;
            }
        }
    }
    return {};
}

QJsonObject toJson(const Book &book) {
    QJsonArray spaces;
    for (const auto &w : book.workspaces) {
        QJsonArray charts;
        for (const auto &c : w.charts) {
            QJsonArray sources;
            for (const auto &s : c.sources) sources << sourceObject(s);
            charts << QJsonObject{
                {"title", c.title}, {"x", c.rect.x()}, {"y", c.rect.y()},
                {"width", c.rect.width()}, {"height", c.rect.height()},
                {"seconds", c.seconds}, {"legend", c.legend}, {"grid", c.grid},
                {"automatic", c.automatic}, {"low", c.low}, {"high", c.high},
                {"unit", c.unit}, {"sources", sources}};
        }
        spaces << QJsonObject{{"name", w.name}, {"charts", charts}};
    }
    return {{"version", formatVersion}, {"active", book.active}, {"workspaces", spaces}};
}

bool parseBook(const QJsonObject &root, Book &book) {
    book.active = root["active"].toInt(-1);
    if (!root["workspaces"].isArray() || root["workspaces"].toArray().size() > maxWorkspaces)
        return false;
    for (const auto &entry : root["workspaces"].toArray()) {
        const auto item = entry.toObject();
        if (!item["charts"].isArray() || item["charts"].toArray().size() > maxCharts) return false;
        auto &w = book.workspaces.emplaceBack();
        w.name = item["name"].toString();
        for (const auto &value : item["charts"].toArray()) {
            const auto obj = value.toObject();
            auto &c = w.charts.emplaceBack();
            c.title = obj["title"].toString();
            const int x = obj["x"].toInt(-1), y = obj["y"].toInt(-1);
            const int width = obj["width"].toInt(), height = obj["height"].toInt();
            // Bound individual dimensions before constructing the QRect.
            if (x < 0 || x >= columns || y < 0 || y >= maxRows ||
                width < minWidth || width > columns || height < minHeight || height > maxRows) return false;
            c.rect = {x, y, width, height};
            c.seconds = obj["seconds"].toInt();
            if (!obj["legend"].isBool() || !obj["grid"].isBool() || !obj["automatic"].isBool() ||
                !obj["unit"].isString() || !obj["sources"].isArray() ||
                obj["sources"].toArray().size() > maxLines) return false;
            c.legend = obj["legend"].toBool();
            c.grid = obj["grid"].toBool();
            c.automatic = obj["automatic"].toBool();
            c.low = obj["low"].toDouble(missingReading);
            c.high = obj["high"].toDouble(missingReading);
            c.unit = obj["unit"].toString();
            for (const auto &source : obj["sources"].toArray())
                if (!parseSource(source.toObject(), c.sources.emplaceBack())) return false;
        }
    }
    return true;
}

} // namespace

QByteArray encodeMetric(const Source &s) {
    if (!validSource(s)) return {};
    return QJsonDocument(sourceObject(s)).toJson(QJsonDocument::Compact);
}

bool decodeMetric(const QByteArray &bytes, Source &s) {
    if (bytes.size() > maxMetricBytes) return false;
    Source parsed;
    if (!parseSource(QJsonDocument::fromJson(bytes).object(), parsed)) return false;
    s = std::move(parsed);
    return true;
}

bool save(const QString &file, const Book &book, QString &error) {
    error = validationError(book);
    if (!error.isEmpty()) return false;
    if (file.isEmpty()) return true;
    const auto bytes = QJsonDocument(toJson(book)).toJson(QJsonDocument::Indented);
    if (bytes.size() > maxBytes) {
        error = "布局文件过大，请减少图表或数据源";
        return false;
    }
    const auto dir = QFileInfo(file).absolutePath();
    if (!QDir().mkpath(dir)) {
        error = "无法创建布局目录";
        return false;
    }
    QSaveFile output(file);
    output.setDirectWriteFallback(false);
    if (!output.open(QIODevice::WriteOnly) || output.write(bytes) != bytes.size() || !output.commit()) {
        error = "保存工作区失败，已保留原配置。 " + output.errorString();
        return false;
    }
    return true;
}

bool load(const QString &file, Book &book, QString &error) {
    error.clear();
    QFile input(file);
    if (file.isEmpty() || !input.exists()) return false;
    if (!input.open(QIODevice::ReadOnly)) {
        error = "读取工作区失败。 " + input.errorString();
        return false;
    }
    const auto bytes = input.read(maxBytes + 1);
    if (input.error() != QFile::NoError || bytes.size() > maxBytes) {
        error = "布局文件过大或读取失败";
        return false;
    }
    const auto document = QJsonDocument::fromJson(bytes);
    Book parsed;
    if (!document.isObject()) error = "布局文件格式无效";
    else if (document.object()["version"].toInt() != formatVersion) error = "不支持此布局版本";
    else if (!parseBook(document.object(), parsed)) error = "布局字段无效";
    else error = validationError(parsed);
    if (!error.isEmpty()) return false;
    book = std::move(parsed);
    return true;
}

} // namespace monitor::dash
