#include "widgets.h"
#include "network_scale.h"
#include "sample_period.h"

#include <QAbstractItemView>
#include <QComboBox>
#include <QFrame>
#include <QGridLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QVBoxLayout>
#include <array>
#include <cmath>
#include <limits>
#include <optional>
#include <utility>

namespace monitor {
namespace {

// Device removal explicitly remaps the remaining slots. A recycled PID
// or reboot is still a different process instance.
struct Binding {
    int device = -1;
    int pid = 0;
    qint64 started = 0;
    QString name;
    QString boot;

    bool operator==(const Binding &) const = default;
    bool sameInstance(const Binding &other) const {
        return device==other.device && pid==other.pid && started==other.started && boot==other.boot;
    }
};

Binding binding(int index, const Device &device, const Process &p)
{
    return {index, p.pid, p.started, p.name,
            device.bootId.isEmpty() ? device.sessionId : device.bootId};
}

struct Layout {
    QString title = QStringLiteral("网卡吞吐量");
    std::array<int, 2> endpoints{0, 0}; // TX, RX
    std::array<Binding, 2> processes{};
};

struct Workspace {
    Layout saved;
    std::optional<Layout> draft;
    bool seeded = false;
    std::array<bool, 2> followCollector{};
    bool customEndpoints = false;
};

QString number(double value, const QString &unit)
{
    return std::isfinite(value) ? QString::number(value, 'f', 1) + unit : QStringLiteral("—");
}

} // namespace

struct DashboardPage::Impl final : QObject {
    Snapshot snapshot;
    std::array<Workspace, 2> workspaces;
    int active = 0;
    bool initialized = false;
    QList<Binding> choices;
    QStringList interfaceLabels;

    QLabel *heading = new QLabel;
    QLabel *hint = new QLabel;
    QPushButton *edit = new QPushButton("编辑布局");
    QPushButton *cancel = new QPushButton("取消");
    QPushButton *apply = new QPushButton("应用");
    Trend *network = new Trend;
    std::array<Trend *, 2> cpu{new Trend, new Trend};
    QFrame *editor = new QFrame;
    QLineEdit *title = new QLineEdit;
    std::array<QComboBox *, 2> endpoint{new QComboBox, new QComboBox};
    std::array<QComboBox *, 2> source{new QComboBox, new QComboBox};

    explicit Impl(DashboardPage *page) : QObject(page)
    {
        auto *root = new QVBoxLayout(page);
        root->setContentsMargins(0, 0, 0, 0);
        root->setSpacing(8);
        auto *bar = new QHBoxLayout;
        network->setObjectName("dashboardNetwork");
        cpu[0]->setObjectName("dashboardCpuLeft");
        cpu[1]->setObjectName("dashboardCpuRight");
        heading->setObjectName("heading");
        hint->setObjectName("muted");
        heading->setTextFormat(Qt::PlainText);
        hint->setTextFormat(Qt::PlainText);
        edit->setObjectName("editDashboard");
        cancel->setObjectName("dashboardCancel");
        apply->setObjectName("primary");
        bar->addWidget(heading);
        bar->addStretch();
        bar->addWidget(hint);
        for (auto *button : {edit, cancel, apply})
            bar->addWidget(button);
        root->addLayout(bar);

        auto *canvas = new QGridLayout;
        canvas->setSpacing(8);
        canvas->addWidget(network, 0, 0, 1, 2);
        canvas->addWidget(cpu[0], 1, 0);
        canvas->addWidget(cpu[1], 1, 1);
        canvas->setColumnStretch(0, 1);
        canvas->setColumnStretch(1, 1);
        canvas->setRowStretch(0, 11);
        canvas->setRowStretch(1, 10);
        auto *body = new QHBoxLayout;
        body->addLayout(canvas, 1);
        body->addWidget(editor);
        root->addLayout(body, 1);

        editor->setObjectName("panel");
        editor->setFixedWidth(242);
        auto *fields = new QVBoxLayout(editor);
        fields->setSpacing(8);
        auto *caption = new QLabel("图表属性");
        caption->setObjectName("section");
        fields->addWidget(caption);
        fields->addWidget(new QLabel("吞吐量图标题"));
        title->setMaxLength(16);
        fields->addWidget(title);
        connect(title, &QLineEdit::textEdited, this, [this](const QString &text) {
            workspaces[active].draft->title = text.trimmed();
            apply->setEnabled(!text.trimmed().isEmpty());
            draw();
        });
        for (int i = 0; i < 2; ++i) {
            fields->addWidget(new QLabel(i ? "接收 RX" : "发送 TX"));
            endpoint[i]->setObjectName(i ? "dashboardRx" : "dashboardTx");
            fields->addWidget(endpoint[i]);
            connect(endpoint[i], &QComboBox::activated, this, [this, i](int index) {
                workspaces[active].draft->endpoints[i] = index;
                draw();
            });
        }
        for (int i = 0; i < 2; ++i) {
            source[i]->setObjectName(i ? "dashboardRightSource" : "dashboardLeftSource");
            source[i]->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
            source[i]->setMaxVisibleItems(16);
            fields->addWidget(new QLabel(i ? "右图 · 进程 CPU" : "左图 · 进程 CPU"));
            fields->addWidget(source[i]);
            connect(source[i], &QComboBox::activated, this, [this, i](int index) {
                if (!workspaces[active].draft || index < 0 || index >= choices.size()) return;
                workspaces[active].draft->processes[i] = choices.at(index);
                hint->setText("编辑预览");
                draw();
            });
        }
        auto *swap = new QPushButton("交换左右图");
        swap->setObjectName("dashboardSwap");
        fields->addWidget(swap);
        fields->addStretch();
        auto *note = new QLabel("布局仅在本次会话中保留");
        note->setObjectName("muted");
        fields->addWidget(note);
        connect(swap, &QPushButton::clicked, this, [this] {
            auto &processes = workspaces[active].draft->processes;
            std::swap(processes[0], processes[1]);
            syncEditor();
            draw();
        });
        connect(edit, &QPushButton::clicked, this, [this] {
            workspaces[active].draft = workspaces[active].saved;
            syncEditor();
            draw();
        });
        connect(cancel, &QPushButton::clicked, this, [this] {
            workspaces[active].draft.reset();
            seed();
            syncEditor();
            draw();
        });
        connect(apply, &QPushButton::clicked, this, [this] {
            auto &workspace = workspaces[active];
            workspace.seeded = true;
            workspace.customEndpoints = true;
            // Once a user explicitly assigns a process, retain that instance.
            for (int i=0; i<2; ++i)
                if (!workspace.saved.processes[i].sameInstance(workspace.draft->processes[i]))
                    workspace.followCollector[i] = false;
            workspace.saved = *workspace.draft;
            workspace.draft.reset();
            syncEditor();
            draw();
        });
        syncEditor();
    }

    bool live() const {
        return !snapshot.devices.isEmpty() && snapshot.devices.first().live;
    }

    // Defaults are chosen once, never re-ranked while the charts are running.
    // Wait for the second sample before choosing a task by CPU.
    void seed()
    {
        auto &ws = workspaces[active];
        if (ws.draft || snapshot.devices.isEmpty()) return;
        auto &layout = ws.saved;
        if (live() && !ws.customEndpoints && snapshot.devices.size()>1) {
            layout.endpoints = {active, 1-active};
            // In the default two-host view each chart follows its own collector.
            // Never replace a manually chosen process with one of the same name.
            for (int i=0; i<2; ++i) {
                const int target = layout.endpoints[i];
                if (!ws.followCollector[i] || layout.processes[i].device != target) {
                    layout.processes[i] = {};
                    layout.processes[i].device = target;
                }
                ws.followCollector[i] = true;
            }
            ws.seeded = true;
        }
        for (int slot=0; slot<2; ++slot) {
            const int i = layout.processes[slot].device;
            if (!ws.followCollector[slot] || i < 0) continue;
            const auto &device = snapshot.devices.at(i);
            if (!device.online) continue;
            for (const auto &p : device.processes) {
                if (p.pid == device.collectorPid && !p.exited && !p.uncertain) {
                    layout.processes[slot] = binding(i, device, p);
                    break;
                }
            }
        }
        if (ws.seeded) return;
        int deviceIndex = active && snapshot.devices.size() > 1 ? 1 : 0;
        if (!live()) {
            layout.endpoints = {deviceIndex, active ? deviceIndex : int(snapshot.devices.size()-1)};
            const auto &device = snapshot.devices.at(deviceIndex);
            for (int i = 0; i < 2 && i < device.processes.size(); ++i)
                layout.processes[i] = binding(deviceIndex, device, device.processes.at(i));
            ws.seeded = true;
            return;
        }
        if (layout.processes[0].device >= 0) {
            deviceIndex = layout.processes[0].device;
        } else if (!snapshot.devices.at(deviceIndex).online) {
            for (int i = 0; i < snapshot.devices.size(); ++i) {
                if (snapshot.devices.at(i).online) {
                    deviceIndex = i;
                    break;
                }
            }
        }
        if (snapshot.devices.size()==1) layout.endpoints = {deviceIndex, deviceIndex};
        const auto &device = snapshot.devices.at(deviceIndex);
        if (!device.online || device.processes.isEmpty()) return;
        const Process *collector = nullptr, *first = nullptr, *second = nullptr;
        for (const auto &p : device.processes) {
            if (p.exited || p.uncertain) continue;
            if (p.pid == device.collectorPid) {
                collector = &p;
                continue;
            }
            if (!std::isfinite(p.cpu)) continue;
            if (!first || p.cpu > first->cpu) {
                second = first;
                first = &p;
            } else if (!second || p.cpu > second->cpu) {
                second = &p;
            }
        }
        if (layout.processes[0].device < 0) {
            const auto *left = collector ? collector : first;
            ws.followCollector[0] = collector != nullptr;
            if (left) layout.processes[0] = binding(deviceIndex, device, *left);
        }
        const auto *right = first && first->pid != layout.processes[0].pid ? first : second;
        if (right) {
            layout.processes[1] = binding(deviceIndex, device, *right);
            ws.seeded = true;
        }
    }

    void syncEditor()
    {
        const auto &draft = workspaces[active].draft;
        heading->setText(live() ? (active ? "进程联调" : "实时监控")
                                : (active ? "雷达点云" : "ADC 转发联调"));
        edit->setVisible(!draft);
        editor->setVisible(bool(draft));
        cancel->setVisible(bool(draft));
        apply->setVisible(bool(draft));
        hint->setText(draft ? "编辑预览" : snapshot.devices.size() > 1
                          ? "近似对齐   ·   最近 60 秒" : "最近 60 秒");
        if (!draft)
            return;

        title->setText(draft->title);
        apply->setEnabled(!draft->title.isEmpty());
        updateChoices(true);
    }

    void updateChoices(bool force)
    {
        const auto &draft = workspaces[active].draft;
        if (!draft) return;
        if (!force)
            for (int i = 0; i < 2; ++i)
                if (source[i]->view()->isVisible() || endpoint[i]->view()->isVisible()) return;
        QList<Binding> available;
        QStringList interfaces;
        for (int d = 0; d < snapshot.devices.size(); ++d) {
            const auto &device = snapshot.devices.at(d);
            const auto &nic = device.interfaceName;
            interfaces << device.name + " · " + (device.online ? nic : QStringLiteral("离线"));
            if (!device.online) continue;
            for (const auto &p : device.processes)
                if (!p.exited && !p.uncertain)
                    available.append(binding(d, device, p));
        }
        if (!force && choices == available && interfaces == interfaceLabels) return;
        choices = std::move(available);
        interfaceLabels = interfaces;
        for (int i = 0; i < 2; ++i) {
            endpoint[i]->clear();
            endpoint[i]->setPlaceholderText("待匹配");
            endpoint[i]->addItems(interfaces);
            endpoint[i]->setCurrentIndex(draft->endpoints[i]);
            source[i]->clear();
            for (const auto &key : choices)
                source[i]->addItem(QString("%1 / %2  ·  %3")
                    .arg(snapshot.devices.at(key.device).name, key.name, QString::number(key.pid)));
            source[i]->setPlaceholderText("待匹配");
            const auto selected = std::find_if(choices.cbegin(),choices.cend(),[&](const Binding &b) {
                return b.sameInstance(draft->processes[i]);
            });
            source[i]->setCurrentIndex(selected == choices.cend() ? -1 : int(selected-choices.cbegin()));
        }
    }

    void drawNetwork(const Layout &layout) const
    {
        if (live()) {
            const auto device = [this](int i) -> const Device * {
                return i >= 0 && i < snapshot.devices.size() ? &snapshot.devices.at(i) : nullptr;
            };
            drawLiveNetwork(network, layout.title,
                            device(layout.endpoints[0]), device(layout.endpoints[1]), true);
            return;
        }
        QList<Series> traffic;
        double low = 250, high = 400;
        for (int i = 0; i < 2; ++i) {
            const int d = layout.endpoints[i];
            if (d < 0 || d >= snapshot.devices.size())
                continue;
            const auto &device = snapshot.devices.at(d);
            const auto &values = i ? device.rxHistory : device.txHistory;
            const QString reading = device.online
                ? number(i ? device.rx : device.tx, " MB/s") : QStringLiteral("离线");
            traffic.append(Series{device.name + " · " + device.interfaceName + (i ? " RX   " : " TX   ") + reading,
                                  i ? amber : teal, values});
            for (double value : values) {
                if (!std::isfinite(value))
                    continue;
                if (value < low)
                    low = 0;
                high = qMax(high, std::ceil(value / 50) * 50);
            }
        }
        network->setData(layout.title, {}, traffic, low, high, "MB/s");
    }

    void draw() const
    {
        const auto &ws = workspaces[active];
        const auto &layout = ws.draft ? *ws.draft : ws.saved;
        drawNetwork(layout);
        for (int i = 0; i < 2; ++i) {
            const auto &key = layout.processes[i];
            const QColor color = i ? violet : blue;
            QString label = "进程";
            QString reading = ws.seeded ? "待匹配" : "等待采样";
            QVector<double> values;
            double age = 0;
            if (key.device >= 0 && key.device < snapshot.devices.size()) {
                const auto &device = snapshot.devices.at(key.device);
                age = device.displayAge;
                label = device.name + " · " + (key.pid ? key.name : QStringLiteral("采集器"));
                for (const auto &proc : device.processes) {
                    if (proc.pid != key.pid || !binding(key.device, device, proc).sameInstance(key))
                        continue;
                    label = device.name + " · " + proc.name;
                    values = visibleHistory(proc.cpuHistory,age);
                    reading = proc.exited ? "已退出" : proc.uncertain ? "未知" : number(proc.cpu, "%");
                    break;
                }
                if (device.live && key.pid) label += " · " + QString::number(key.pid);
                if (!device.online)
                    reading = "离线";
            }
            double top = live() ? 5 : 50, minimum = std::numeric_limits<double>::infinity();
            for (double value : values) {
                if (!std::isfinite(value))
                    continue;
                minimum = qMin(minimum, value);
                const double step = live() && value < 50 ? 5 : 50;
                top = qMax(top, std::ceil(value / step) * step);
            }
            const double bottom = !live() && std::isfinite(minimum) && minimum >= top - 40 ? top - 40 : 0;
            cpu[i]->setAccessibleName(label + "  CPU");
            cpu[i]->setAccessibleDescription(reading);
            cpu[i]->setData(label + "  CPU", reading, {{"CPU", color, values, age}}, bottom, top, "%");
        }
    }
};

DashboardPage::DashboardPage(QWidget *parent) : QWidget(parent), ui_(new Impl(this)) {}

QString DashboardPage::cadence() const
{
    const auto &ws=ui_->workspaces[ui_->active];
    const auto &layout=ws.draft ? *ws.draft : ws.saved;
    const auto &devices=ui_->snapshot.devices;
    int period=0;
    for (int i : {layout.endpoints[0],layout.endpoints[1],
                  layout.processes[0].device,layout.processes[1].device}) {
        if (i<0 || i>=devices.size() || !devices.at(i).online) continue;
        const int ms=devices.at(i).intervalMs;
        if (period && period!=ms) return "混合周期";
        period=ms;
    }
    return period ? intervalText(period) : QStringLiteral("暂无实时数据");
}

void DashboardPage::forgetDevice(int index, bool removed)
{
    const auto remap = [=](int &slot) {
        if (slot == index) slot = -1;
        else if (removed && slot > index) --slot;
    };
    for (auto &ws : ui_->workspaces) {
        if (!ws.seeded && !ws.draft) {
            ws = {};
            continue;
        }
        ws.customEndpoints = true;
        for (auto *layout : {&ws.saved, ws.draft ? &*ws.draft : nullptr}) {
            if (!layout) continue;
            for (auto &endpoint : layout->endpoints) remap(endpoint);
            for (auto &task : layout->processes) {
                remap(task.device);
                if (task.device < 0) task = {};
            }
        }
        for (int i=0; i<2; ++i)
            if (ws.saved.processes[i].device < 0) ws.followCollector[i] = false;
    }
    ui_->initialized = false;
    ui_->snapshot = {};
}

void DashboardPage::refresh(const Snapshot &snapshot, int workspace)
{
    ui_->snapshot = snapshot;
    const int index = workspace == 1 ? 1 : 0;
    const bool change = index != ui_->active || !ui_->initialized;
    ui_->active = index;
    ui_->initialized = !snapshot.devices.isEmpty();
    ui_->seed();
    if (change)
        ui_->syncEditor();
    else
        ui_->updateChoices(false);
    ui_->draw();
}

void DashboardPage::addProcess(int device, const Process &process)
{
    if (device < 0 || device >= ui_->snapshot.devices.size() || process.exited || process.uncertain)
        return;
    auto &workspace = ui_->workspaces[ui_->active];
    if (!workspace.draft)
        workspace.draft = workspace.saved;
    auto &targets = workspace.draft->processes;
    const Binding key = binding(device, ui_->snapshot.devices.at(device), process);
    const int slot = key.sameInstance(targets[0]) || targets[0].device < 0 ? 0 : 1;
    targets[slot] = key;
    ui_->syncEditor();
    ui_->hint->setText((slot ? QStringLiteral("右图预览 · ") : QStringLiteral("左图预览 · "))
                       + process.name);
    ui_->draw();
}

} // namespace monitor
