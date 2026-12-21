#include "widgets.h"

#include <QAbstractTableModel>
#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QHash>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPainter>
#include <QPushButton>
#include <QScrollBar>
#include <QScopedValueRollback>
#include <QSortFilterProxyModel>
#include <QStyledItemDelegate>
#include <QTableView>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <utility>

namespace monitor {
namespace {
using Key = QPair<int, qint64>;
Key key(const Process &p) { return {p.pid, p.started}; }
enum Column { Name, Pid, User, Cpu, Rss, Threads, State, Runtime, Count };
const QStringList headers{"名称", "PID", "用户", "CPU", "RSS", "线程", "状态", "运行时间"};

QString elapsed(qint64 s) {
    s = std::max<qint64>(s, 0);
    return QString("%1:%2:%3").arg(s / 3600, 2, 10, QChar('0'))
        .arg(s / 60 % 60, 2, 10, QChar('0')).arg(s % 60, 2, 10, QChar('0'));
}

QString metric(double value, const QString &unit, int decimals = 1) {
    return std::isfinite(value) ? QString::number(value, 'f', decimals) + unit : QString("—");
}

QString processState(const Process &p, bool online) {
    if (p.exited) return "已退出";
    if (!online) return "离线";
    if (p.uncertain || p.state.isEmpty()) return "未知";
    return p.state;
}

// Preserve source row identity when CPU-based sorting moves an instance.
class ProcessModel final : public QAbstractTableModel {
public:
    QList<Process> rows;
    qint64 now = 0;
    bool online = true;
    bool live = false;
    bool complete = true;

    void update(const Device &device, qint64 seconds, bool changedDevice) {
        online = device.online;
        live = device.live;
        complete = device.processesComplete;
        now = seconds;
        if (changedDevice) {
            beginResetModel();
            rows.clear();
            endResetModel();
        }
        QHash<Key, int> pending;
        for (int i = 0; i < device.processes.size(); ++i) {
            const auto &p = device.processes.at(i);
            pending.insert(key(p), i);
        }
        for (int i = rows.size() - 1; i >= 0; --i) {
            const Key id = key(rows.at(i));
            if (pending.contains(id)) {
                rows[i] = device.processes.at(pending.take(id));
            } else {
                beginRemoveRows({}, i, i);
                rows.removeAt(i);
                endRemoveRows();
            }
        }
        if (!pending.isEmpty()) {
            beginInsertRows({}, rows.size(), rows.size() + pending.size() - 1);
            for (const auto &p : device.processes)
                if (pending.contains(key(p))) rows.append(p);
            endInsertRows();
        }
        if (!rows.isEmpty()) emit dataChanged(index(0, 0), index(rows.size() - 1, Count - 1));
    }
    int find(Key id) const {
        for (int i = 0; i < rows.size(); ++i)
            if (key(rows.at(i)) == id) return i;
        return -1;
    }
    int rowCount(const QModelIndex &parent = {}) const override { return parent.isValid() ? 0 : rows.size(); }
    int columnCount(const QModelIndex &parent = {}) const override { return parent.isValid() ? 0 : Count; }
    QVariant headerData(int col, Qt::Orientation orientation, int role) const override {
        if (orientation == Qt::Horizontal && role == Qt::DisplayRole) return headers.value(col);
        return {};
    }
    QVariant data(const QModelIndex &idx, int role) const override {
        if (!idx.isValid()) return {};
        const auto &p = rows.at(idx.row());
        const int c = idx.column();
        const bool inactive = p.exited || p.uncertain || !online;
        // The live instance key uses kernel ticks, not seconds on the UI clock.
        const auto runtime = live ? p.runtimeSeconds : now - p.started;
        if (role == Qt::ToolTipRole) {
            const auto text = c == Name && !p.path.isEmpty() ? p.path : data(idx, Qt::DisplayRole).toString();
            return "<qt>" + text.toHtmlEscaped() + "</qt>";
        }
        if (role == Qt::ForegroundRole && inactive) return QColor("#8795a5");
        if (role == Qt::TextAlignmentRole)
            return int(c == Name ? Qt::AlignLeft | Qt::AlignVCenter : Qt::AlignCenter);
        if (role == Qt::UserRole) {
            if (c == Cpu) return std::isfinite(p.cpu) ? p.cpu : -1.;
            if (c == Rss) return std::isfinite(p.rssMiB) ? p.rssMiB : -1.;
            if (c == Runtime) return runtime;
            return data(idx, Qt::DisplayRole);
        }
        if (role != Qt::DisplayRole) return {};
        if (inactive && c >= Cpu && c <= Threads) return QString("—");
        switch (c) {
        case Name: return p.name;
        case Pid: return p.pid;
        case User: return p.user;
        case Cpu: return metric(p.cpu, "%");
        case Rss: return metric(p.rssMiB, " MiB", 0);
        case Threads: return p.threads;
        case State: return processState(p, online) + (!inactive && p.fresh ? " · 新" : "");
        case Runtime: return inactive || runtime < 0 ? QString("—") : elapsed(runtime);
        }
        return {};
    }
};

class ProcessFilter final : public QSortFilterProxyModel {
public:
    QString search, state;
    void filter(QString text, QString status) {
        search = text.trimmed();
        state = status;
        invalidate();
    }
    const Process &at(int sourceRow) const {
        return static_cast<const ProcessModel *>(sourceModel())->rows.at(sourceRow);
    }
    bool filterAcceptsRow(int row, const QModelIndex &) const override {
        const auto &p = at(row);
        const auto *model = static_cast<const ProcessModel *>(sourceModel());
        return (state.isEmpty() || processState(p, model->online) == state)
            && (search.isEmpty() || p.name.contains(search, Qt::CaseInsensitive)
                || QString::number(p.pid).contains(search) || p.user.contains(search, Qt::CaseInsensitive));
    }
    bool lessThan(const QModelIndex &a, const QModelIndex &b) const override {
        const auto rank = [](const Process &p) { return p.exited ? 2 : p.uncertain ? 1 : 0; };
        const int left = rank(at(a.row())), right = rank(at(b.row()));
        if (left != right)
            return sortOrder() == Qt::AscendingOrder ? left < right : right < left;
        return QSortFilterProxyModel::lessThan(a, b);
    }
};

class ProcessDelegate final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    void paint(QPainter *p, const QStyleOptionViewItem &opt, const QModelIndex &idx) const override {
        QStyledItemDelegate::paint(p, opt, idx);
        const QRect r = opt.rect.adjusted(2, 2, -2, -2);
        if (idx.column() == Cpu && idx.data().toString().endsWith('%')) {
            const double ratio = std::clamp(idx.data(Qt::UserRole).toDouble() / 100., 0., 1.);
            p->fillRect(r.left(), r.top(), qRound(r.width() * ratio), r.height(), QColor(42, 144, 255, 60));
        }
        if (idx.column() == Name && opt.state.testFlag(QStyle::State_Selected))
            p->fillRect(opt.rect.left(), opt.rect.top(), 3, opt.rect.height(), blue);
        if (idx.column() == State && idx.data().toString().startsWith("运行")) {
            p->save();
            p->setRenderHint(QPainter::Antialiasing);
            p->setPen(Qt::NoPen);
            p->setBrush(QColor("#2fbe82"));
            p->drawEllipse(QPoint(r.left() + 4, r.center().y()), 3, 3);
            p->restore();
        }
    }
};

QLabel *label(const char *name, const QString &value = {}) {
    auto *l = new QLabel(value);
    l->setObjectName(name);
    l->setTextFormat(Qt::PlainText);
    return l;
}

QVBoxLayout *panel(QBoxLayout *parent, int weight = 0, int margin = 10) {
    auto *frame = new QFrame;
    frame->setObjectName("panel");
    parent->addWidget(frame, weight);
    auto *layout = new QVBoxLayout(frame);
    layout->setContentsMargins(margin, margin, margin, margin);
    layout->setSpacing(5);
    return layout;
}
} // namespace

struct ProcessPage::Impl : QObject {
    ProcessModel model;
    ProcessFilter proxy;
    QTableView *table = new QTableView;
    QLineEdit *search = new QLineEdit;
    QComboBox *filter = new QComboBox;
    QLabel *title = label("heading"), *summary = label("muted"), *events = label("processEvents");
    QLabel *name = label("processName"), *state = label("processState"), *info = label("muted");
    QLabel *path = label("muted");
    QPushButton *pin = new QPushButton("固定"), *add = new QPushButton("＋ 添加到仪表盘");
    Trend *cpu = new Trend, *rss = new Trend;
    int device = -1;
    QString boot;
    Key selected{}, pinned{};
    bool updating = false;

    explicit Impl(ProcessPage *page) : QObject(page) {
        auto *root = new QVBoxLayout(page);
        root->setContentsMargins(0, 0, 0, 0);
        root->setSpacing(7);
        auto *bar = new QHBoxLayout;
        root->addLayout(bar);
        bar->addWidget(title);
        bar->addSpacing(8);
        summary->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        bar->addWidget(summary, 1);
        search->setObjectName("processSearch");
        search->setPlaceholderText("搜索名称、PID 或用户");
        search->setClearButtonEnabled(true);
        search->setMinimumWidth(170);
        filter->setObjectName("processFilter");
        filter->addItems({"全部状态", "运行", "休眠", "已退出", "不可中断", "停止", "僵尸", "终止", "未知", "离线"});
        bar->addWidget(search);
        bar->addWidget(filter);
        auto *columns = new QPushButton("列");
        auto *menu = new QMenu(columns);
        for (int col = 1; col < Count; ++col) {
            auto *action = menu->addAction(headers.at(col));
            action->setCheckable(true);
            action->setChecked(true);
            connect(action, &QAction::toggled, this, [this, col](bool visible) {
                table->setColumnHidden(col, !visible);
            });
        }
        columns->setMenu(menu);
        bar->addWidget(columns);

        auto *body = new QHBoxLayout;
        auto *left = new QVBoxLayout;
        root->addLayout(body, 1);
        body->addLayout(left, 65);
        proxy.setSourceModel(&model);
        proxy.setSortRole(Qt::UserRole);
        table->setObjectName("processTable");
        table->setModel(&proxy);
        table->setItemDelegate(new ProcessDelegate(table));
        table->setSelectionMode(QAbstractItemView::SingleSelection);
        table->setSelectionBehavior(QAbstractItemView::SelectRows);
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table->setSortingEnabled(true);
        table->sortByColumn(Cpu, Qt::DescendingOrder);
        table->verticalHeader()->hide();
        table->verticalHeader()->setDefaultSectionSize(27);
        table->setShowGrid(false);
        table->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
        auto *header = table->horizontalHeader();
        header->setMinimumSectionSize(43);
        header->setStretchLastSection(true);
        const int widths[]{155, 68, 78, 79, 79, 52, 86, 90};
        for (int col = 0; col < Count; ++col) table->setColumnWidth(col, widths[col]);
        left->addWidget(table, 1);
        auto *log = panel(left, 0, 8);
        log->addWidget(label("section", "最近事件"));
        events->setTextInteractionFlags(Qt::TextSelectableByMouse);
        events->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        events->setMinimumHeight(42);
        log->addWidget(events);

        auto *right = new QVBoxLayout;
        body->addLayout(right, 35);
        auto *details = panel(right);
        auto *heading = new QHBoxLayout;
        auto font = name->font();
        font.setBold(true);
        font.setPixelSize(17);
        name->setFont(font);
        name->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        heading->addWidget(name, 1);
        pin->setObjectName("processPin");
        pin->setCheckable(true);
        heading->addWidget(pin);
        details->addLayout(heading);
        details->addWidget(state);
        details->addWidget(info);
        path->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        path->setTextInteractionFlags(Qt::TextSelectableByMouse);
        details->addWidget(path);
        right->addWidget(cpu, 1);
        right->addWidget(rss, 1);
        auto *foot = new QHBoxLayout;
        foot->addWidget(label("muted", "最近 60 秒"), 1);
        add->setObjectName("processAdd");
        foot->addWidget(add);
        right->addLayout(foot);

        connect(table->selectionModel(), &QItemSelectionModel::currentRowChanged, this,
                [this](const QModelIndex &index) {
            if (updating || !index.isValid()) return;
            selected = key(proxy.at(proxy.mapToSource(index).row()));
            inspect();
        });
        connect(pin, &QPushButton::toggled, this, [this](bool checked) {
            pinned = checked ? selected : Key{};
            inspect();
        });
        connect(add, &QPushButton::clicked, this, [this, page] {
            const auto i = model.find(target());
            if (i < 0 || !page->addToDashboard) return;
            const Process process = model.rows.at(i);
            page->addToDashboard(device, process);
        });
        const auto changeFilter = [this] {
            QScopedValueRollback<bool> guard(updating, true);
            proxy.filter(search->text(), filter->currentIndex() ? filter->currentText() : QString());
            restoreSelection(true);
        };
        connect(search, &QLineEdit::textChanged, this, changeFilter);
        connect(filter, &QComboBox::currentIndexChanged, this, changeFilter);
        table->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(table, &QTableView::customContextMenuRequested, this, [this](QPoint point) {
            const auto idx = table->indexAt(point);
            if (!idx.isValid()) return;
            const auto p = proxy.at(proxy.mapToSource(idx).row());
            QMenu menu(table);
            auto *copy = menu.addAction("复制进程信息");
            if (menu.exec(table->viewport()->mapToGlobal(point)) == copy)
                QApplication::clipboard()->setText(QString("%1   PID %2   %3   %4").arg(p.name).arg(p.pid).arg(p.user, p.path));
        });
    }

    Key target() const { return pin->isChecked() ? pinned : selected; }

    void inspect() {
        const int i = model.find(target());
        pin->setText(pin->isChecked() ? "取消固定" : "固定");
        pin->setEnabled(i >= 0 || pin->isChecked());
        add->setEnabled(i >= 0 && model.online && !model.rows.at(i).exited && !model.rows.at(i).uncertain);
        if (i < 0) {
            name->setText(pin->isChecked() ? "实例已过期" : "未选择进程");
            name->setToolTip({});
            state->clear();
            info->clear();
            path->clear();
            path->setToolTip({});
            cpu->setData("CPU", "—", {}, 0, 100, "%");
            rss->setData("常驻内存 RSS", "—", {}, 0, 100, "MiB");
            return;
        }
        const auto &p = model.rows.at(i);
        name->setText(p.name);
        name->setToolTip("<qt>" + p.name.toHtmlEscaped() + "</qt>");
        state->setText(QString("%1    |    PID %2    ·    %3")
            .arg(processState(p, model.online), QString::number(p.pid), p.user));
        info->setText(QString("父进程 %1    线程 %2    运行 %3").arg(p.parentPid).arg(p.threads)
                      .arg(model.index(i, Runtime).data().toString()));
        if (p.uncertain && model.online)
            path->setText("本次扫描未读到此实例，等待复核");
        else if (model.live && p.path.isEmpty())
            path->setText(QString("启动标识   %1 ticks").arg(p.started));
        else
            path->setText(p.path.isEmpty() ? "路径不可用" : p.path);
        path->setToolTip("<qt>" + path->text().toHtmlEscaped() + "</qt>");
        auto upper = [](const QVector<double> &v, double base, double step) {
            for (auto x : v) if (std::isfinite(x)) base = std::max(base, x);
            return std::ceil(base / step) * step;
        };
        cpu->setData("CPU（单核 100%）", model.index(i, Cpu).data().toString(),
                     {{QString(), blue, p.cpuHistory}}, 0, upper(p.cpuHistory, 100, 50), "%");
        rss->setData("常驻内存 RSS", model.index(i, Rss).data().toString(),
                     {{QString(), violet, p.rssHistory}}, 0, upper(p.rssHistory, 8, 32), "MiB");
    }

    void restoreSelection(bool chooseFirst) {
        auto row = proxy.mapFromSource(model.index(model.find(selected), Name));
        if (!row.isValid() && chooseFirst && proxy.rowCount() > 0) {
            row = proxy.index(0, Name);
            selected = key(proxy.at(proxy.mapToSource(row).row()));
        }
        if (!row.isValid()) {
            table->selectionModel()->clear();
            selected = {};
        } else if (table->currentIndex().row() != row.row() || !table->selectionModel()->hasSelection()) {
            table->selectRow(row.row());
        }
        int live = 0, running = 0, sleeping = 0;
        for (const auto &p : std::as_const(model.rows)) {
            if (p.exited || p.uncertain) continue;
            ++live;
            running += p.state == "运行";
            sleeping += p.state == "休眠";
        }
        QString caption;
        if (!model.online) caption = model.rows.isEmpty() ? "离线" : "离线 · 上次采样";
        else {
            if (!model.complete) caption = "部分缺测   ·   ";
            if (!search->text().isEmpty() || filter->currentIndex())
                caption += QString("匹配 %1 行   ·   %2 个进程").arg(proxy.rowCount()).arg(live);
            else
                caption += QString("%1 个进程    |    运行 %2    休眠 %3").arg(live).arg(running).arg(sleeping);
        }
        summary->setText(caption);
        inspect();
    }
};

ProcessPage::ProcessPage(QWidget *parent) : QWidget(parent), ui_(new Impl(this)) {}

void ProcessPage::refresh(const Snapshot &snapshot, int currentDevice) {
    if (currentDevice < 0 || currentDevice >= snapshot.devices.size()) return;
    auto &ui = *ui_;
    QScopedValueRollback<bool> guard(ui.updating, true);
    const auto &device = snapshot.devices.at(currentDevice);
    const auto boot = device.bootId.isEmpty() ? device.sessionId : device.bootId;
    const bool changed = ui.device != currentDevice || ui.boot != boot;
    const int scroll = ui.table->verticalScrollBar()->value();
    if (changed) {
        ui.device = currentDevice;
        ui.boot = boot;
        ui.selected = {};
        ui.pin->setChecked(false);
    }
    ui.title->setText(ui.title->fontMetrics().elidedText(device.name, Qt::ElideRight, 190) + "   /   进程");
    ui.model.update(device, snapshot.seconds, changed);
    ui.events->setText(device.events.isEmpty() ? "暂无事件" : device.events.mid(0, 2).join('\n'));
    if (device.live && ui.selected.first == 0 && device.collectorPid > 0) {
        for (const auto &p : device.processes) {
            if (p.pid == device.collectorPid && !p.exited && !p.uncertain) {
                ui.selected = key(p);
                break;
            }
        }
    }
    ui.restoreSelection(true);
    ui.table->verticalScrollBar()->setValue(changed ? 0 : scroll);
}

void ProcessPage::selectProcess(int pid) {
    auto &ui = *ui_;
    for (const auto &p : std::as_const(ui.model.rows)) {
        if (p.pid != pid || p.exited || p.uncertain) continue;
        ui.search->clear();
        ui.filter->setCurrentIndex(0);
        ui.pin->setChecked(false);
        ui.selected = key(p);
        ui.restoreSelection(false);
        ui.table->scrollTo(ui.table->currentIndex());
        return;
    }
}

} // namespace monitor
