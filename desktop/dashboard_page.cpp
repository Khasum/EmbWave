#include "widgets.h"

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

// Device positions are stable in DemoSource. A recycled PID is a new instance.
struct Binding {
    int device = -1;
    int pid = 0;
    qint64 started = 0;
    QString name;

    bool operator==(const Binding &) const = default;
};

struct Layout {
    QString title = QStringLiteral("网卡吞吐量");
    std::array<int, 2> endpoints{0, 2}; // TX, RX
    std::array<Binding, 2> processes{};
};

struct Workspace {
    Layout saved;
    std::optional<Layout> draft;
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
        heading->setObjectName("heading");
        hint->setObjectName("muted");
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
            fields->addWidget(endpoint[i]);
            connect(endpoint[i], &QComboBox::activated, this, [this, i](int index) {
                workspaces[active].draft->endpoints[i] = index;
                draw();
            });
        }
        for (int i = 0; i < 2; ++i) {
            source[i]->setObjectName(i ? "dashboardRightSource" : "dashboardLeftSource");
            fields->addWidget(new QLabel(i ? "右图 · 进程 CPU" : "左图 · 进程 CPU"));
            fields->addWidget(source[i]);
            connect(source[i], &QComboBox::activated, this, [this, i](int index) {
                workspaces[active].draft->processes[i] = choices.at(index);
                hint->setText("编辑预览");
                draw();
            });
        }
        auto *swap = new QPushButton("交换左右图");
        swap->setObjectName("dashboardSwap");
        fields->addWidget(swap);
        fields->addStretch();
        auto *note = new QLabel("布局仅在本次演示中保留");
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
            syncEditor();
            draw();
        });
        connect(apply, &QPushButton::clicked, this, [this] {
            auto &workspace = workspaces[active];
            workspace.saved = *workspace.draft;
            workspace.draft.reset();
            syncEditor();
            draw();
        });
        syncEditor();
    }

    void syncEditor()
    {
        const auto &draft = workspaces[active].draft;
        heading->setText(active ? "雷达点云" : "ADC 转发联调");
        edit->setVisible(!draft);
        editor->setVisible(bool(draft));
        cancel->setVisible(bool(draft));
        apply->setVisible(bool(draft));
        hint->setText(draft ? "编辑预览" : "近似对齐   ·   最近 60 秒");
        if (!draft)
            return;

        title->setText(draft->title);
        apply->setEnabled(!draft->title.isEmpty());
        choices.clear();
        QStringList interfaces;
        for (int d = 0; d < snapshot.devices.size(); ++d) {
            const auto &device = snapshot.devices.at(d);
            interfaces << device.name + " · eth0";
            for (const auto &p : device.processes)
                if (!p.exited)
                    choices.append(Binding{d, p.pid, p.started, p.name});
        }
        for (int i = 0; i < 2; ++i) {
            endpoint[i]->clear();
            endpoint[i]->addItems(interfaces);
            endpoint[i]->setCurrentIndex(draft->endpoints[i]);
            source[i]->clear();
            for (const auto &key : choices)
                source[i]->addItem(QString("%1 / %2  ·  %3")
                    .arg(snapshot.devices.at(key.device).name, key.name).arg(key.pid));
            source[i]->setPlaceholderText("待匹配");
            source[i]->setCurrentIndex(choices.indexOf(draft->processes[i]));
        }
    }

    void draw() const
    {
        const auto &ws = workspaces[active];
        const auto &layout = ws.draft ? *ws.draft : ws.saved;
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
            traffic.append(Series{device.name + (i ? " · eth0 RX   " : " · eth0 TX   ") + reading,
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
        for (int i = 0; i < 2; ++i) {
            const auto &key = layout.processes[i];
            const QColor color = i ? violet : blue;
            QString label = key.name;
            QString reading = "待匹配";
            QVector<double> values;
            if (key.device >= 0 && key.device < snapshot.devices.size()) {
                const auto &device = snapshot.devices.at(key.device);
                label = device.name + " · " + key.name;
                for (const auto &proc : device.processes) {
                    if (proc.pid != key.pid || proc.started != key.started)
                        continue;
                    values = proc.cpuHistory;
                    reading = proc.exited ? "已退出" : number(proc.cpu, "%");
                    break;
                }
                if (!device.online)
                    reading = "离线";
            }
            double top = 50, minimum = std::numeric_limits<double>::infinity();
            for (double value : values) {
                if (!std::isfinite(value))
                    continue;
                minimum = qMin(minimum, value);
                top = qMax(top, std::ceil(value / 50) * 50);
            }
            const double bottom = std::isfinite(minimum) && minimum >= top - 40 ? top - 40 : 0;
            cpu[i]->setData(label + "  CPU", reading, {{"CPU", color, values}}, bottom, top, "%");
        }
    }
};

DashboardPage::DashboardPage(QWidget *parent) : QWidget(parent), ui_(new Impl(this)) {}

void DashboardPage::refresh(const Snapshot &snapshot, int workspace)
{
    ui_->snapshot = snapshot;
    const int index = workspace == 1 ? 1 : 0;
    const bool change = index != ui_->active || !ui_->initialized;
    ui_->active = index;
    if (!ui_->initialized && snapshot.devices.size() >= 3) {
        ui_->workspaces[1].saved.endpoints = {1, 1};
        for (int d = 0; d < 2; ++d) {
            const auto &list = snapshot.devices.at(d).processes;
            for (int i = 0; i < 2 && i < list.size(); ++i) {
                const auto &p = list.at(i);
                ui_->workspaces[d].saved.processes[i] = {d, p.pid, p.started, p.name};
            }
        }
        ui_->initialized = true;
    }
    if (change)
        ui_->syncEditor();
    ui_->draw();
}

void DashboardPage::addProcess(int device, const Process &process)
{
    auto &workspace = ui_->workspaces[ui_->active];
    if (!workspace.draft)
        workspace.draft = workspace.saved;
    auto &targets = workspace.draft->processes;
    const Binding key{device, process.pid, process.started, process.name};
    const int slot = key == targets[0] ? 0 : 1;
    targets[slot] = key;
    ui_->syncEditor();
    ui_->hint->setText((slot ? QStringLiteral("右图预览 · ") : QStringLiteral("左图预览 · "))
                       + process.name);
    ui_->draw();
}

} // namespace monitor
