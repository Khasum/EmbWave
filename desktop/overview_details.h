#pragma once

#include "network_scale.h"
#include <QApplication>
#include <QClipboard>
#include <QDialog>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QTabWidget>
#include <QVBoxLayout>

namespace monitor::overview {

inline QString shown(const QString &value) {
    return value.isEmpty() ? QStringLiteral("—") : value;
}
inline QString num(double value, int digits = 1) {
    return std::isfinite(value) ? QString::number(value, 'f', digits) : QStringLiteral("—");
}
inline QString percent(double value) {
    return std::isfinite(value) ? num(value) + "%" : QStringLiteral("—");
}
inline QString received(const Device &d) {
    return d.lastSample.isValid() ? d.lastSample.toString("HH:mm:ss") : QStringLiteral("未采样");
}
inline QString load(const Device &d) {
    QStringList values;
    for (double n : d.load) values << num(n, 2);
    return values.size() == 3 ? values.join(" / ") : QStringLiteral("—");
}
inline QString tip(const QString &text) {
    return "<qt>" + text.toHtmlEscaped().replace('\n', "<br>") + "</qt>";
}
inline QLabel *caption(const QString &text, const QString &role) {
    auto *l = new QLabel(text);
    l->setObjectName(role);
    l->setTextFormat(Qt::PlainText);
    return l;
}
inline QTableWidget *table(const QString &id, const QStringList &headers) {
    auto *t = new QTableWidget(0, int(headers.size()));
    t->setObjectName(id);
    t->setHorizontalHeaderLabels(headers);
    t->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    t->verticalHeader()->hide();
    t->verticalHeader()->setMinimumSectionSize(20);
    t->verticalHeader()->setDefaultSectionSize(27);
    t->setShowGrid(false);
    t->setWordWrap(false);
    t->setEditTriggers(QAbstractItemView::NoEditTriggers);
    t->setSelectionBehavior(QAbstractItemView::SelectRows);
    t->setSelectionMode(QAbstractItemView::SingleSelection);
    return t;
}
inline void setRows(QTableWidget *t, int count) {
    const int old = t->rowCount();
    if (old == count) return;
    t->setRowCount(count);
    for (int i=old; i<count; ++i)
        for (int j=0; j<t->columnCount(); ++j) {
            auto *item = new QTableWidgetItem;
            item->setTextAlignment(Qt::AlignCenter);
            t->setItem(i,j,item);
        }
}
inline void cells(QTableWidget *t, int row, const QStringList &values) {
    for (int col=0; col<values.size(); ++col) {
        auto *cell = t->item(row,col);
        if (cell->text() == values[col]) continue;
        cell->setText(values[col]);
        cell->setToolTip(tip(values[col]));
    }
}

// The dialog follows the overview selection and its frozen/live snapshot.
// Only the open tab needs to materialize rows, especially for large mount lists.
class Details final : public QDialog {
    QLabel *name = caption({}, "heading"), *stamp = caption({}, "muted"), *note = caption({}, "muted");
    QTabWidget *tabs = new QTabWidget;
    QTableWidget *system = table("systemMetrics", {"主机与内存", "当前值"});
    QTableWidget *modes = table("cpuModes", {"整机 CPU 分项", "当前占比"});
    QTableWidget *cores = table("coreMetrics", {"逻辑核心", "当前使用率", "60 秒峰值"});
    Trend *coreTrend = new Trend;
    QString selectedCore;
    QTableWidget *network = table("networkMetrics",
        {"接口", "方向", "状态", "当前", "最小", "平均", "最大", "累计字节", "包数", "错误", "丢弃", "地址"});
    QTableWidget *files = table("filesystemMetrics",
        {"挂载点", "类型", "容量 (GB)", "已用 (GB)", "可用 (GB)", "使用率", "状态"});
    Device device;
    NetworkScale scale{0};

    void hostRows() {
        const auto &d = device;
        const auto gb = [](double v) {
            if (!std::isfinite(v)) return QStringLiteral("不可用");
            return QString::number(v,'g',6) + " GB";
        };
        const auto swap = d.swapTotalGB == 0 ? QStringLiteral("无 Swap") :
            !std::isfinite(d.swapTotalGB) ? QStringLiteral("不可用") :
            gb(d.swapUsedGB) + "  /  " + gb(d.swapFreeGB) + "  /  " + gb(d.swapTotalGB);
        const QList<QStringList> data = {
            {"主机名", shown(d.hostname)}, {"地址", shown(d.ip)}, {"发行版", shown(d.os)},
            {"内核", shown(d.kernel)}, {"架构", shown(d.arch)}, {"板卡", shown(d.board)},
            {"CPU 型号", shown(d.cpuModel)}, {"在线逻辑核心", d.onlineCpus ? QString::number(d.onlineCpus) : "—"},
            {"运行时间", shown(d.uptime)}, {"负载均值   1 / 5 / 15 分钟", load(d)},
            {"可见进程 / 线程", QString("%1  /  %2").arg(d.processCount).arg(d.threadCount) +
                                    (d.processesComplete ? "" : "    ·    部分缺测")},
            {"内存   已用 / 总量", gb(d.memoryGB) + "  /  " + gb(d.totalGB)},
            {"可用内存   MemAvailable", gb(d.availableGB)}, {"缓存   Cached", gb(d.cachedGB)},
            {"Swap   已用 / 空闲 / 总量", swap}, {"采样周期", QString::number(d.intervalMs)+" ms"},
            {"采集器 PID / 采样耗时", d.collectorPid > 0 ?
                QString::number(d.collectorPid) + "  /  " + num(d.sampleMs, 2) + " ms" : QStringLiteral("—")}
        };
        setRows(system, int(data.size()));
        for (int i=0; i<data.size(); ++i) {
            cells(system, i, data[i]);
            system->item(i,1)->setTextAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        }
        note->setText("已用内存 = MemTotal − MemAvailable。容量采用十进制 GB。");
    }

    void showCore() {
        const auto &d = device;
        const int i = d.coreNames.indexOf(selectedCore);
        const auto label = i < 0 ? QStringLiteral("暂无分核数据") : selectedCore + "  ·  使用率";
        const auto value = d.online ? percent(d.coreCurrent.value(i, missingReading)) : QStringLiteral("离线");
        coreTrend->setAccessibleName(label);
        coreTrend->setData(label,value,{{label,blue,d.coreHistories.value(selectedCore)}},0,100,"%");
    }

    void cpuRows() {
        const auto &d = device;
        const QStringList labels{"用户态 user", "低优先级 nice", "内核态 system", "空闲 idle",
                                 "I/O 等待 iowait", "硬中断 irq", "软中断 softirq", "被占用 steal"};
        setRows(modes, int(labels.size()) + 1);
        cells(modes, 0, {"整机使用率", percent(d.cpu)});
        for (int i=0; i<labels.size(); ++i)
            cells(modes, i+1, {labels[i], percent(d.cpuPct.value(i, missingReading))});
        const QSignalBlocker block(cores);
        setRows(cores, int(d.coreNames.size()));
        for (int i=0; i<d.coreNames.size(); ++i)
            cells(cores, i, {d.coreNames[i], percent(d.coreCurrent.value(i, missingReading)),
                             percent(d.corePeaks.value(i, missingReading))});
        if (!d.coreNames.contains(selectedCore)) selectedCore = d.coreNames.value(0);
        const int row = d.coreNames.indexOf(selectedCore);
        if (row >= 0 && row != cores->currentRow()) cores->selectRow(row);
        showCore();
        note->setText((d.cpuComplete ? QString() : QStringLiteral("部分核心缺测。")) +
                      "选中逻辑核心查看趋势。整机使用率不含 idle 和 iowait。各核心峰值可能发生在不同时间。");
    }

    void networkRows() {
        const auto &d = device;
        setRows(network, int(d.interfaces.size()) * 2);
        int row = 0;
        for (const auto &nic : d.interfaces) {
            const auto it = d.networks.constFind(nic);
            if (it == d.networks.cend()) continue;
            for (const auto *io : {&it->rx, &it->tx}) {
                double low = missingReading, high = missingReading, sum = 0;
                int n = 0;
                for (double v : io->history) {
                    if (!std::isfinite(v)) continue;
                    low = std::fmin(low, v);
                    high = std::fmax(high, v);
                    sum += v;
                    ++n;
                }
                cells(network, row, {nic, io == &it->rx ? "RX" : "TX", shown(it->state),
                    scale.number(io->rate), scale.number(low), scale.number(n ? sum/n : missingReading),
                    scale.number(high), QString::number(io->bytes), QString::number(io->packets),
                    QString::number(io->errors), QString::number(io->dropped), shown(it->addresses.join(", "))});
                auto font = network->item(row,0)->font();
                font.setBold(nic == d.interfaceName);
                network->item(row++,0)->setFont(font);
            }
        }
        QStringList notes;
        if (!d.networkComplete) notes << "部分接口缺测";
        if (!d.interfaceName.isEmpty() && !d.interfaces.contains(d.interfaceName))
            notes << d.interfaceName+" 接口不可用";
        if (row == 0) notes << "暂无网卡数据";
        notes << "速率单位 " + scale.unit << "最近 60 秒有效样本的最小值、算术平均值和最大值";
        note->setText(notes.join("    ·    "));
    }

    void mountRows() {
        const auto &d = device;
        setRows(files, int(d.volumes.size()));
        for (int i=0; i<d.volumes.size(); ++i) {
            const auto &fs = d.volumes[i];
            cells(files, i, {fs.mountpoint, shown(fs.type), num(fs.totalGB,3), num(fs.usedGB,3),
                             num(fs.availableGB,3), percent(fs.usedPct),
                             fs.error.isEmpty() ? QStringLiteral("正常") : "不可用 · "+fs.error});
        }
        note->setText((d.filesystemsComplete ? QString() : QStringLiteral("部分挂载点缺测。")) +
                      "可用空间按普通账户计算。存在预留块时，可用与已用之和可能小于总量。");
    }

    void render() {
        if (tabs->currentIndex() == 0) hostRows();
        else if (tabs->currentIndex() == 1) cpuRows();
        else if (tabs->currentIndex() == 2) networkRows();
        else mountRows();
    }

    void copyPage() const {
        QStringList lines{name->text() + "\t" + stamp->text(), tabs->tabText(tabs->currentIndex())};
        for (auto *t : {system, modes, cores, network, files}) {
            if (!t->isVisible()) continue;
            for (int row=-1; row<t->rowCount(); ++row) {
                QStringList columns;
                for (int j=0; j<t->columnCount(); ++j)
                    columns << (row < 0 ? t->horizontalHeaderItem(j) : t->item(row,j))->text();
                lines << columns.join('\t');
            }
        }
        lines << note->text();
        QApplication::clipboard()->setText(lines.join('\n'));
    }

public:
    explicit Details(QWidget *parent) : QDialog(parent) {
        setObjectName("deviceDetails");
        setWindowTitle("设备指标详情");
        resize(QSize(1130,650).boundedTo(parent->window()->size() - QSize(48,48)));
        auto *layout = new QVBoxLayout(this);
        auto *header = new QHBoxLayout;
        name->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        header->addWidget(name,1);
        header->addWidget(stamp);
        layout->addLayout(header);
        tabs->setObjectName("metricTabs");
        tabs->setStyleSheet("QTabWidget::pane {border:0;} QTabBar::tab {border:0; "
                            "padding:8px 18px; background:palette(button); color:palette(text);}"
                            "QTabBar::tab:selected {background:palette(highlight); border-bottom:2px solid #2996ff;}");
        layout->addWidget(tabs,1);
        system->horizontalHeader()->setSectionResizeMode(0,QHeaderView::Fixed);
        system->setColumnWidth(0,240);
        tabs->addTab(system,"主机与内存");
        auto *cpu = new QWidget;
        auto *cpuLayout = new QVBoxLayout(cpu);
        cpuLayout->setContentsMargins(0,0,0,0);
        auto *split = new QHBoxLayout;
        cpuLayout->addLayout(split,3);
        split->addWidget(modes,2);
        split->addWidget(cores,3);
        coreTrend->setObjectName("coreTrend");
        cpuLayout->addWidget(coreTrend,2);
        connect(cores,&QTableWidget::currentCellChanged,this,[this](int row){
            if (row < 0 || row >= device.coreNames.size()) return;
            selectedCore=device.coreNames.at(row);
            showCore();
        });
        tabs->addTab(cpu,"CPU");
        tabs->addTab(network,"网络");
        tabs->addTab(files,"文件系统");
        for (auto *t : {network,files}) {
            t->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
            t->horizontalHeader()->setStretchLastSection(true);
            t->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
        }
        const int widths[]{92,48,74,82,82,82,82,126,94,54,54,130};
        for (int i=0; i<network->columnCount(); ++i) network->setColumnWidth(i,widths[i]);
        files->setColumnWidth(0,290);
        auto *foot = new QHBoxLayout;
        note->setWordWrap(true);
        foot->addWidget(note,1);
        auto *copy = new QPushButton("复制本页");
        copy->setObjectName("copyMetrics");
        auto *close = new QPushButton("关闭");
        foot->addWidget(copy);
        foot->addWidget(close);
        layout->addLayout(foot);
        connect(tabs,&QTabWidget::currentChanged,this,[this]{render();});
        connect(copy,&QPushButton::clicked,this,[this]{copyPage();});
        connect(close,&QPushButton::clicked,this,&QDialog::close);
    }

    void refresh(const Device &d, const NetworkScale &rates, int tab = -1) {
        device = d;
        scale = rates;
        name->setText(d.name + "    ·    " + shown(d.ip));
        name->setToolTip(tip(name->text()));
        stamp->setText((d.online ? QStringLiteral("接收于  ") : QStringLiteral("离线    ·    最后接收于  ")) +
                       d.lastSample.toString("yyyy-MM-dd HH:mm:ss"));
        if (tab >= 0 && tab != tabs->currentIndex()) tabs->setCurrentIndex(tab);
        else render();
    }
};
} // namespace monitor::overview
