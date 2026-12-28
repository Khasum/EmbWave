#include "widgets.h"

#include <QAbstractTableModel>
#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDialog>
#include <QEvent>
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
#include <QTableWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <utility>

namespace monitor {
namespace {
enum Column { Name, Pid, User, Cpu, Rss, Threads, State, Runtime, Count };
const QStringList headers{"名称", "PID", "用户", "CPU", "RSS", "线程", "状态", "运行时间"};

QString elapsed(qint64 s) {
    if (s < 0) return "—";
    return QString("%1:%2:%3").arg(s / 3600, 2, 10, QChar('0'))
        .arg(s / 60 % 60, 2, 10, QChar('0')).arg(s % 60, 2, 10, QChar('0'));
}

QString timeText(const QDateTime &stamp, bool date = false) {
    if (!stamp.isValid()) return "—";
    return stamp.toString(date ? "yyyy-MM-dd HH:mm:ss.zzz" : "HH:mm:ss");
}

QString tip(const QString &text) {
    return "<qt>" + text.toHtmlEscaped().replace('\n', "<br>") + "</qt>";
}

QString eventLink(const ProcessKey &id) {
    // An earlier click must not target a new event inserted at row zero.
    return QString("proc-%1-%2-%3").arg(id.pid).arg(id.started)
        .arg(QString::fromLatin1(id.bootId.toUtf8().toHex()));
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
    QString deviceName;
    QHash<ProcessKey,int> sourceIndex;
    bool online = true;
    bool supportsPaths = false;
    bool complete = true;

    void update(const Device &device, bool changedDevice) {
        online = device.online;
        deviceName = device.name;
        supportsPaths = device.supportsPaths;
        complete = device.processesComplete;
        if (changedDevice) {
            beginResetModel();
            rows.clear();
            endResetModel();
        }
        // A stable process table needs neither re-indexing nor per-row
        // copies. Share the immutable list while identity and order match.
        if (rows.size() == device.processes.size() &&
            std::equal(rows.cbegin(), rows.cend(), device.processes.cbegin(),
                [](const Process &a, const Process &b) {
                    return a.pid == b.pid && a.started == b.started && a.bootId == b.bootId;
                })) {
            if (rows.isEmpty()) sourceIndex.clear();
            else {
                rows = device.processes;
                emit dataChanged(index(0, 0), index(rows.size() - 1, Count - 1));
            }
            return;
        }
        QHash<ProcessKey, int> pending;
        pending.reserve(device.processes.size());
        for (int i = 0; i < device.processes.size(); ++i) {
            const auto &p = device.processes.at(i);
            pending.insert(p.key(), i);
        }
        for (int i = rows.size() - 1; i >= 0; --i) {
            const auto id = rows.at(i).key();
            if (pending.contains(id)) {
                rows[i] = device.processes.at(pending.take(id));
            } else {
                // Returning to this page after a burst of process turnover
                // can retire hundreds of consecutive rows. Notify the proxy
                // once per range, preserving the indices of surviving rows.
                const int last = i;
                while (i > 0 && !pending.contains(rows.at(i-1).key())) --i;
                beginRemoveRows({}, i, last);
                rows.remove(i, last - i + 1);
                endRemoveRows();
            }
        }
        if (!pending.isEmpty()) {
            beginInsertRows({}, rows.size(), rows.size() + pending.size() - 1);
            for (const auto &p : device.processes)
                if (pending.contains(p.key())) rows.append(p);
            endInsertRows();
        }
        sourceIndex.clear();
        for (int i = 0; i < rows.size(); ++i) sourceIndex.insert(rows.at(i).key(), i);
        if (!rows.isEmpty()) emit dataChanged(index(0, 0), index(rows.size() - 1, Count - 1));
    }
    int find(const ProcessKey &id) const { return sourceIndex.value(id, -1); }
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
        const auto runtime = p.runtimeSeconds;
        if (role == Qt::UserRole+1) return p.started;
        if (role == Qt::UserRole+2) return p.bootId;
        if (role == Qt::ToolTipRole) {
            if (c == Name || c == Pid || c == State) {
                auto text = QString("%1   PID %2   ·   启动标识 %3\n首次观测 %4")
                    .arg(p.name, QString::number(p.pid), QString::number(p.started), timeText(p.firstSeen,true));
                if (p.exited) text += "\n" + p.exitReason + "   " + timeText(p.exitedAt,true);
                if (!p.path.isEmpty()) text += "\n" + p.path;
                return tip(text);
            }
            return tip(data(idx, Qt::DisplayRole).toString());
        }
        if (role == Qt::ForegroundRole && inactive) return QApplication::palette().color(QPalette::PlaceholderText);
        if (role == Qt::TextAlignmentRole)
            return int(c == Name ? Qt::AlignLeft | Qt::AlignVCenter : Qt::AlignCenter);
        if (role == Qt::UserRole) {
            if (c == Threads) return p.threads;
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
        case Runtime: return elapsed(runtime);
        }
        return {};
    }
};

class ProcessFilter final : public QSortFilterProxyModel {
public:
    QString search, state, user;
    void filter(QString text, QString status, QString account) {
        search = text.trimmed();
        state = status;
        user = account;
        invalidate();
    }
    const Process &at(int sourceRow) const {
        return static_cast<const ProcessModel *>(sourceModel())->rows.at(sourceRow);
    }
    bool filterAcceptsRow(int row, const QModelIndex &) const override {
        const auto &p = at(row);
        const auto *model = static_cast<const ProcessModel *>(sourceModel());
        return (state.isEmpty() || processState(p, model->online) == state)
            && (user.isEmpty() || p.user == user)
            && (search.isEmpty() || p.name.contains(search, Qt::CaseInsensitive)
                || QString::number(p.pid).contains(search) || p.user.contains(search, Qt::CaseInsensitive));
    }
    bool lessThan(const QModelIndex &a, const QModelIndex &b) const override {
        const auto rank = [](const Process &p) { return p.exited ? 2 : p.uncertain ? 1 : 0; };
        const int left = rank(at(a.row())), right = rank(at(b.row()));
        if (left != right)
            return sortOrder() == Qt::AscendingOrder ? left < right : right < left;
        // Raw values keep "100%" above "9%" and multi-digit PIDs in order.
        if (a.column()==Pid || a.column()==Cpu || a.column()==Rss ||
            a.column()==Threads || a.column()==Runtime)
            return a.data(Qt::UserRole).toDouble() < b.data(Qt::UserRole).toDouble();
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

QVBoxLayout *panel(QBoxLayout *parent, int margin = 8) {
    auto *frame = new QFrame;
    frame->setObjectName("panel");
    parent->addWidget(frame);
    auto *layout = new QVBoxLayout(frame);
    layout->setContentsMargins(margin, margin, margin, margin);
    layout->setSpacing(3);
    return layout;
}

// Each instance carries its own history span. Until a subscription expands
// the buffer, switching to ten minutes must leave the older region blank.
void plot(Trend *chart, const QString &title, QColor color, QString unit,
          const QVector<double> &source, int span, int seconds, double step,
          bool available, bool frozen) {
    const int count = source.isEmpty() ? 0 : 1 + int(source.size()-1) * seconds / span;
    QVector<double> values;
    if (count <= source.size())
        values = source.sliced(source.size()-count);
    else {
        values.fill(missingReading, count-source.size());
        values.append(source);
    }
    double peak = 0, last = missingReading;
    int valid = 0;
    for (double v : std::as_const(values)) {
        if (!std::isfinite(v)) continue;
        ++valid;
        last = v;
        peak = std::max(peak,v);
    }
    const double value = frozen ? last : available && count ? values.constLast() : missingReading;
    QString reading = metric(value,unit=="%" || unit.isEmpty() ? unit : " " + unit,unit.isEmpty() ? 0 : 1);
    if (frozen && std::isfinite(value)) reading.prepend("末值   ");
    chart->setAccessibleName(title);
    chart->setAccessibleDescription(reading);
    chart->setProperty("historySeconds",seconds);
    chart->setProperty("sampleSlots",count);
    chart->setProperty("validSamples",valid);
    chart->setProperty("lastValue",last);
    const double high = unit=="%" ? std::max(100.,std::ceil(peak/step)*step)
                                  : std::max(step,std::ceil(1.04*peak/step)*step);
    chart->setData(title,reading,{{{},color,values}},0,high,unit,seconds);
}

struct ViewState {
    ProcessKey selected, pinned, anchor;
    QString search, account;
    int status = 0, window = 0, scroll = 0;
    QSet<ProcessKey> tracking;
};

QString processText(const Process &p, const ProcessModel &model) {
    const auto state = processState(p,model.online);
    QStringList lines{model.deviceName + "  ·  " + p.name + "  ·  " + state,
        QString("PID %1    PPID %2    用户 %3").arg(p.pid).arg(p.parentPid).arg(p.user),
        "启动标识 " + QString::number(p.started) + "    Boot / Session ID " + p.bootId,
        "路径 " + (p.path.isEmpty() ? QStringLiteral("不可用") : p.path),
        "首次观测 " + timeText(p.firstSeen,true), "末次观测 " + timeText(p.lastSeen,true),
        "运行时间 " + elapsed(p.runtimeSeconds)};
    if (p.exited) lines << p.exitReason + "    " + timeText(p.exitedAt,true);
    if (!p.uncertain)
        lines << (p.exited ? "退出前   " : "末次   ") + QStringLiteral("CPU ") + metric(p.cpu,"%")
            + "    RSS " + metric(p.rssMiB," MiB") + "    线程 " + QString::number(p.threads);
    return lines.join('\n');
}
} // namespace

struct ProcessPage::Impl : QObject {
    ProcessPage *page;
    ProcessModel model;
    ProcessFilter proxy;
    QTableView *table = new QTableView;
    QLineEdit *search = new QLineEdit;
    QComboBox *filter = new QComboBox, *users = new QComboBox, *window = new QComboBox;
    QPushButton *reset = new QPushButton("重置"), *toggle = new QPushButton("详情");
    QLabel *title = label("heading"), *summary = label("processSummary"), *events = label("processEvents");
    QLabel *name = label("processName"), *state = label("processState"), *info = label("muted");
    QLabel *path = label("processPath"), *timing = label("processTiming");
    QWidget *right = new QWidget;
    QPushButton *copy = new QPushButton("复制"), *pin = new QPushButton("固定");
    QPushButton *copyPath = new QPushButton("复制路径");
    QPushButton *watch = new QPushButton("变量波形");
    QPushButton *debug = new QPushButton("调试工作区");
    QPushButton *add = new QPushButton("＋ 添加到仪表盘"), *options = new QPushButton("▾");
    QPushButton *allEvents = new QPushButton("全部事件  ›");
    Trend *cpu = new Trend, *rss = new Trend, *threads = new Trend;
    QDialog *eventDialog = nullptr;
    QTableWidget *eventTable = nullptr;
    ProcessKey pressedEvent, menuTarget;
    QMenu *destinations=new QMenu(options);
    QStringList workspaces;
    QList<ProcessEvent> recent;
    int device = -1;
    QHash<int, ViewState> views;
    QStringList accounts;
    bool updating = false;

    explicit Impl(ProcessPage *owner) : QObject(owner), page(owner) {
        page->installEventFilter(this);
        auto *root = new QVBoxLayout(page);
        root->setContentsMargins(0,0,0,0);
        root->setSpacing(7);
        auto *bar = new QHBoxLayout;
        root->addLayout(bar);
        bar->addWidget(title);
        title->setMaximumWidth(216);
        bar->addSpacing(4);
        summary->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        bar->addWidget(summary,1);
        search->setObjectName("processSearch");
        search->setPlaceholderText("搜索名称、PID 或用户");
        search->setClearButtonEnabled(true);
        search->setFixedWidth(174);
        users->setObjectName("processUserFilter");
        users->addItem("全部用户");
        users->setFixedWidth(105);
        filter->setObjectName("processFilter");
        filter->addItems({"全部状态","运行","休眠","已退出","不可中断","停止","跟踪停止","僵尸",
                          "终止","空闲","停放","唤醒","未知","离线"});
        filter->setFixedWidth(98);
        reset->setObjectName("processReset");
        toggle->setObjectName("processDetailsToggle");
        toggle->setCheckable(true);
        toggle->setChecked(true);
        toggle->setToolTip("展开或收起进程详情");
        bar->addWidget(search);
        bar->addWidget(users);
        bar->addWidget(filter);
        bar->addWidget(reset);
        auto *columns = new QPushButton("列");
        columns->setObjectName("processColumns");
        auto *menu = new QMenu(columns);
        for (int col=1; col<Count; ++col) {
            auto *action = menu->addAction(headers.at(col));
            action->setCheckable(true);
            action->setChecked(true);
            connect(action,&QAction::toggled,this,[this,col](bool on){table->setColumnHidden(col,!on);});
        }
        columns->setMenu(menu);
        bar->addWidget(columns);
        bar->addWidget(toggle);

        auto *body = new QHBoxLayout;
        auto *left = new QVBoxLayout;
        root->addLayout(body,1);
        body->addLayout(left,65);
        proxy.setSourceModel(&model);
        proxy.setSortRole(Qt::UserRole);
        table->setObjectName("processTable");
        table->setModel(&proxy);
        table->setItemDelegate(new ProcessDelegate(table));
        table->setSelectionMode(QAbstractItemView::SingleSelection);
        table->setSelectionBehavior(QAbstractItemView::SelectRows);
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table->setSortingEnabled(true);
        table->sortByColumn(Cpu,Qt::DescendingOrder);
        table->verticalHeader()->hide();
        table->verticalHeader()->setDefaultSectionSize(27);
        table->setShowGrid(false);
        table->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
        table->setVerticalScrollMode(QAbstractItemView::ScrollPerItem);
        table->setWordWrap(false);
        auto *header = table->horizontalHeader();
        header->setMinimumSectionSize(43);
        header->setStretchLastSection(true);
        const int widths[]{149,63,68,74,85,51,89,86};
        for (int col=0; col<Count; ++col) table->setColumnWidth(col,widths[col]);
        left->addWidget(table,1);
        auto *log = panel(left);
        auto *eventBar = new QHBoxLayout;
        eventBar->addWidget(label("section","最近事件"),1);
        allEvents->setObjectName("processAllEvents");
        eventBar->addWidget(allEvents);
        log->addLayout(eventBar);
        events->setTextFormat(Qt::RichText);
        events->setWordWrap(false);
        events->setTextInteractionFlags(Qt::LinksAccessibleByMouse|Qt::LinksAccessibleByKeyboard);
        events->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        events->setMinimumHeight(42);
        log->addWidget(events);

        right->setObjectName("processDetails");
        body->addWidget(right,35);
        auto *side = new QVBoxLayout(right);
        side->setContentsMargins(0,0,0,0);
        side->setSpacing(5);
        auto *details = panel(side);
        auto *heading = new QHBoxLayout;
        name->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        heading->addWidget(name,1);
        copy->setObjectName("processCopy");
        copy->setToolTip("复制当前实例信息");
        heading->addWidget(copy);
        pin->setObjectName("processPin");
        pin->setCheckable(true);
        heading->addWidget(pin);
        details->addLayout(heading);
        copyPath->setObjectName("processCopyPath");
        copyPath->setToolTip("复制完整的可执行文件路径");
        copyPath->setStyleSheet("QPushButton { color:palette(link); padding:0 1px; min-height:16px; "
                                "background:transparent; border:0; }");
        connect(copyPath,&QPushButton::clicked,this,[this]{
            const int i=model.find(target());
            if (i>=0 && !model.rows.at(i).path.isEmpty())
                QApplication::clipboard()->setText(model.rows.at(i).path);
        });
        for (auto *w : {state,info,path,timing}) {
            w->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
            w->setTextInteractionFlags(Qt::TextSelectableByMouse);
            if (w==path) {
                auto *row=new QHBoxLayout;
                row->addWidget(path,1);
                row->addWidget(copyPath);
                details->addLayout(row);
            } else details->addWidget(w);
        }
        cpu->setObjectName("processCpu");
        rss->setObjectName("processRss");
        threads->setObjectName("processThreads");
        side->addWidget(cpu,4);
        side->addWidget(rss,4);
        side->addWidget(threads,3);
        auto *foot = new QHBoxLayout;
        window->setObjectName("processWindow");
        window->addItem("最近 60 秒",60);
        window->addItem("最近 10 分钟",600);
        window->setMinimumWidth(120);
        window->setToolTip("选中或固定后开始延长历史，缺测区间留空。退出回看的零点是最后一次采样。");
        foot->addWidget(window);
        foot->addStretch();
        watch->setObjectName("processWatch");
        watch->setToolTip("观察已授权进程的静态变量 · 只读 · 需要 DWARF 调试信息");
        foot->addWidget(watch);
        debug->setObjectName("processDebug");
        debug->setToolTip("打开源码、Watch 与高速示波器 · Ctrl+4");
        foot->addWidget(debug);
        connect(debug,&QPushButton::clicked,this,[this] {
            const int i=model.find(target());
            if (i<0 || !page->debugProcess || !model.online) return;
            const auto p=model.rows.at(i);
            if (!p.exited && !p.uncertain) page->debugProcess(device,p);
        });
        connect(watch,&QPushButton::clicked,this,[this]{
            const int i=model.find(target());
            if (i<0 || !page->watchProcess || !model.online) return;
            const auto p=model.rows.at(i);
            if (!p.exited && !p.uncertain) page->watchProcess(device,p);
        });
        add->setObjectName("processAdd");
        options->setObjectName("processAddOptions");
        options->setMenu(destinations);
        options->setFixedWidth(26);
        options->setStyleSheet("QPushButton { padding:4px 1px; } QPushButton::menu-indicator { width:0; }");
        options->setToolTip("选择工作区和指标");
        options->setAccessibleName("选择工作区和指标");
        add->setToolTip("把 CPU 使用率添加到当前工作区");
        connect(destinations,&QMenu::aboutToShow,this,[this] {menuTarget=target();});
        foot->addWidget(add);
        foot->addWidget(options);
        side->addLayout(foot);

        connect(toggle,&QPushButton::toggled,right,&QWidget::setVisible);
        connect(table,&QTableView::clicked,this,[this]{toggle->setChecked(true);});
        connect(table,&QTableView::doubleClicked,this,[this]{
            toggle->setChecked(true);
            pin->setFocus(Qt::OtherFocusReason);
        });
        connect(table->selectionModel(),&QItemSelectionModel::currentRowChanged,this,
                [this](const QModelIndex &index) {
            if (updating || !index.isValid()) return;
            view().selected = proxy.at(proxy.mapToSource(index).row()).key();
            inspect();
        });
        connect(pin,&QPushButton::toggled,this,[this](bool checked) {
            if (updating) return;
            view().pinned = checked ? view().selected : ProcessKey{};
            inspect();
        });
        connect(window,&QComboBox::currentIndexChanged,this,[this](int index) {
            if (updating) return;
            view().window=index;
            inspect();
        });
        connect(copy,&QPushButton::clicked,this,[this]{
            const int i = model.find(target());
            if (i>=0) QApplication::clipboard()->setText(processText(model.rows.at(i),model));
        });
        connect(add,&QPushButton::clicked,this,[this] {
            const auto i = model.find(target());
            if (i<0 || !page->addToDashboard) return;
            const Process process = model.rows.at(i);
            page->addToDashboard(device,process);
        });

        connect(search,&QLineEdit::textChanged,this,[this]{filterChanged();});
        connect(users,&QComboBox::currentIndexChanged,this,[this]{filterChanged();});
        connect(filter,&QComboBox::currentIndexChanged,this,[this]{filterChanged();});
        connect(reset,&QPushButton::clicked,this,[this]{clearFilters();});
        connect(events,&QLabel::linkActivated,this,[this](const QString &url){
            for (const auto &e : std::as_const(recent))
                if (eventLink(e.key)==url) {jump(e.key); break;}
        });
        connect(allEvents,&QPushButton::clicked,this,[this]{showEvents();});
        table->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(table,&QTableView::customContextMenuRequested,this,[this](QPoint point){
            const auto idx=table->indexAt(point);
            if (!idx.isValid()) return;
            const auto p=proxy.at(proxy.mapToSource(idx).row());
            const auto text=processText(p,model);
            const int source=device;
            QMenu menu(table);
            auto *inspect=page->debugProcess ? menu.addAction("打开调试工作区") : nullptr;
            if (inspect) inspect->setEnabled(model.online && !p.exited && !p.uncertain);
            auto *observe=page->watchProcess ? menu.addAction("变量波形…") : nullptr;
            if (observe) observe->setEnabled(model.online && !p.exited && !p.uncertain);
            auto *action=menu.addAction("复制进程信息");
            auto *picked=menu.exec(table->viewport()->mapToGlobal(point));
            if (picked==action) QApplication::clipboard()->setText(text);
            if (observe && picked==observe && page->watchProcess) page->watchProcess(source,p);
            if (inspect && picked==inspect && page->debugProcess) page->debugProcess(source,p);
        });
    }

    void setWorkspaces(const QStringList &names) {
        if (names==workspaces && !destinations->isEmpty()) return;
        workspaces=names;
        destinations->clear();
        qDeleteAll(destinations->findChildren<QMenu *>(QString(),Qt::FindDirectChildrenOnly));
        const QStringList metrics{"CPU 使用率","常驻内存 RSS","线程数"};
        for (int i=0; i<std::max(1,int(names.size())); ++i) {
            auto *menu=destinations->addMenu(names.isEmpty() ? "新建工作区" :
                QString("工作区 %1 · %2").arg(i+1).arg(QString(names.at(i)).replace("&","&&")));
            for (int j=0; j<metrics.size(); ++j) {
                menu->addAction(metrics.at(j),this,[this,i,j] {
                    const int row=model.find(menuTarget);
                    if (row<0 || !model.online || !page->addMetric) return;
                    const Process p=model.rows.at(row);
                    if (!p.exited && !p.uncertain) page->addMetric(device,p,i,j);
                });
            }
        }
    }

    bool eventFilter(QObject *object,QEvent *event) override {
        if (object==page && event->type()==QEvent::Hide && eventDialog) eventDialog->hide();
        return false;
    }

    ViewState &view() { return views[device]; }
    ProcessKey target() { return view().pinned.pid ? view().pinned : view().selected; }

    void syncTracking() {
        auto &v = view();
        QSet<ProcessKey> next;
        for (const auto &id : {v.selected,v.pinned}) {
            const int row = model.find(id);
            if (row>=0 && !model.rows.at(row).exited) next.insert(id);
        }
        if (next == v.tracking) return;
        v.tracking = next;
        if (page->trackingChanged) page->trackingChanged();
    }

    void inspect() {
        syncTracking();
        const auto id = target();
        const int i = model.find(id);
        pin->setText(pin->isChecked() ? "取消固定" : "固定");
        pin->setEnabled(i>=0 || pin->isChecked());
        copy->setEnabled(i>=0);
        copyPath->setVisible(i>=0 && !model.rows.at(i).path.isEmpty());
        const bool live = i>=0 && model.online && !model.rows.at(i).exited && !model.rows.at(i).uncertain;
        add->setEnabled(live);
        watch->setVisible(bool(page->watchProcess));
        debug->setVisible(bool(page->debugProcess));
        debug->setEnabled(live);
        watch->setEnabled(live);
        options->setEnabled(live);
        window->setEnabled(i>=0);
        name->setProperty("started",id.started);
        name->setProperty("bootId",id.bootId);
        name->setProperty("pid",id.pid);
        if (i<0) {
            name->setText(id.pid ? "实例已过期" : "未选择进程");
            name->setToolTip({});
            for (auto *field : {state,info,path,timing}) {
                field->clear();
                field->setToolTip({});
            }
            if (id.pid) state->setText(QString("PID %1   ·   当前无可用历史").arg(id.pid));
        } else {
            const auto &p = model.rows.at(i);
            name->setText(p.name);
            name->setToolTip(tip(processText(p,model)));
            state->setText(QString("%1    |    PID %2    ·    %3")
                    .arg(processState(p,model.online),QString::number(p.pid),p.user));
            state->setToolTip(tip(state->text()));
            info->setText(QString("父进程 %1    线程 %2    运行 %3")
                          .arg(p.parentPid).arg(p.threads).arg(elapsed(p.runtimeSeconds)));
            info->setToolTip(tip(info->text()));
            QString exe=p.path;
            if (exe.isEmpty())
                exe = !model.supportsPaths ? "此采集器不提供路径" :
                      live ? "路径待采集或不可读" : "未获得可执行文件路径";
            path->setText(exe);
            path->setToolTip(tip(exe));
            const QString seen = "初见 " + timeText(p.firstSeen);
            const QString last = "末次 " + timeText(p.lastSeen);
            const auto timingText = p.exited
                ? "退出回看   ·   " + last + "   ·   " + p.exitReason + " " + timeText(p.exitedAt)
                : !model.online ? "离线   ·   " + last
                : p.uncertain ? "扫描缺测，等待复核   ·   " + last
                : seen + "   ·   启动标识 " + QString::number(p.started);
            timing->setText(timingText);
            timing->setToolTip(tip(processText(p,model)));
        }
        const Process empty;
        const auto &p = i<0 ? empty : model.rows.at(i);
        const int seconds=window->currentData().toInt();
        plot(cpu,"CPU（单核 100%）",blue,"%",p.cpuHistory,p.historySeconds,seconds,50,live,p.exited);
        plot(rss,"常驻内存 RSS",violet,"MiB",p.rssHistory,p.historySeconds,seconds,8,live,p.exited);
        plot(threads,"线程数",teal,{},p.threadHistory,p.historySeconds,seconds,4,live,p.exited);
    }

    void updateUsers() {
        QSet<QString> unique;
        for (const auto &p : std::as_const(model.rows)) unique.insert(p.user);
        if (!view().account.isEmpty()) unique.insert(view().account);
        auto names=unique.values();
        names.sort(Qt::CaseInsensitive);
        if (names!=accounts) {
            accounts=names;
            users->clear();
            users->addItem("全部用户");
            for (const auto &account : std::as_const(accounts)) users->addItem(account,account);
        }
        users->setCurrentIndex(int(accounts.indexOf(view().account))+1);
    }

    QModelIndex proxyRow(const ProcessKey &id) const {
        return proxy.mapFromSource(model.index(model.find(id),Name));
    }

    void restoreSelection(bool allowFallback) {
        auto &v=view();
        auto row=proxyRow(v.selected);
        if (!row.isValid() && allowFallback) {
            row=proxy.index(0,Name);
            v.selected=row.isValid() ? proxy.at(proxy.mapToSource(row).row()).key() : ProcessKey{};
        }
        if (!row.isValid())
            table->selectionModel()->clear();
        else if (table->currentIndex().row()!=row.row() || !table->selectionModel()->hasSelection())
            table->selectRow(row.row());

        int live=0, running=0, sleeping=0, exited=0;
        for (const auto &p : std::as_const(model.rows)) {
            if (p.exited) { ++exited; continue; }
            if (p.uncertain) continue;
            ++live;
            running += p.state=="运行";
            sleeping += p.state=="休眠";
        }
        QString caption;
        const bool filtered = !v.search.isEmpty() || v.status || !v.account.isEmpty();
        if (!model.online) caption = model.rows.isEmpty() ? "离线" : "离线 · 末次采样";
        else if (!model.complete) caption = "部分缺测";
        if (!caption.isEmpty()) caption += "   ·   ";
        if (filtered) caption += QString("匹配 %1 / %2 行").arg(proxy.rowCount()).arg(model.rows.size());
        else if (model.online) caption += QString("%1 个进程   ·   运行 %2   休眠 %3").arg(live).arg(running).arg(sleeping);
        else caption += QString("%1 行").arg(model.rows.size());
        if (exited) caption += QString("   ·   已退出 %1").arg(exited);
        summary->setText(caption);
        summary->setToolTip(tip(caption));
        reset->setEnabled(filtered);
        inspect();
    }

    void applyFilters() {
        auto &v=view();
        proxy.filter(v.search,v.status ? filter->itemText(v.status) : QString(),v.account);
    }

    void filterChanged() {
        if (updating || device<0) return;
        QScopedValueRollback<bool> guard(updating,true);
        auto &v=view();
        v.search=search->text();
        v.status=filter->currentIndex();
        v.account=users->currentData().toString();
        applyFilters();
        restoreSelection(true);
        table->scrollTo(table->currentIndex());
    }

    void clearFilters() {
        {
            QScopedValueRollback<bool> guard(updating,true);
            search->clear();
            filter->setCurrentIndex(0);
            users->setCurrentIndex(0);
        }
        filterChanged();
    }

    // An explicit jump from an event or overview must never resolve by PID
    // alone. An expired link opens a tombstone rather than a recycled instance.
    void jump(ProcessKey id) {
        QScopedValueRollback<bool> guard(updating,true);
        auto &v=view();
        v.search.clear();
        v.account.clear();
        v.status=0;
        search->clear();
        filter->setCurrentIndex(0);
        users->setCurrentIndex(0);
        applyFilters();
        v.pinned={};
        pin->setChecked(false);
        v.selected=std::move(id);
        toggle->setChecked(true);
        restoreSelection(false);
        table->scrollTo(table->currentIndex(),QAbstractItemView::PositionAtCenter);
    }

    void showEvents() {
        if (!eventDialog) {
            eventDialog=new QDialog(page);
            eventDialog->setObjectName("processEventDialog");
            eventDialog->resize(720,430);
            auto *layout=new QVBoxLayout(eventDialog);
            layout->addWidget(label("muted","时间为本机观测时刻。点击事件定位实例，已退出实例可回看 60 秒。"));
            eventTable=new QTableWidget(0,5);
            eventTable->setObjectName("processEventTable");
            eventTable->setHorizontalHeaderLabels({"时间","事件","名称","PID","设备"});
            eventTable->setSelectionBehavior(QAbstractItemView::SelectRows);
            eventTable->setSelectionMode(QAbstractItemView::SingleSelection);
            eventTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
            eventTable->verticalHeader()->hide();
            eventTable->horizontalHeader()->setSectionResizeMode(2,QHeaderView::Stretch);
            eventTable->setColumnWidth(0,115);
            eventTable->setColumnWidth(4,142);
            eventTable->setShowGrid(false);
            eventTable->setCursor(Qt::PointingHandCursor);
            layout->addWidget(eventTable);
            connect(eventTable,&QTableWidget::cellPressed,this,[this](int row,int){
                pressedEvent=recent.value(row).key;
            });
            connect(eventTable,&QTableWidget::cellClicked,this,[this]{
                if (!pressedEvent.pid) return;
                eventDialog->hide();
                jump(pressedEvent);
            });
        }
        fillEvents();
        eventDialog->show();
        eventDialog->raise();
    }

    void fillEvents() {
        eventDialog->setWindowTitle(model.deviceName + "  ·  进程事件");
        eventTable->setRowCount(int(recent.size()));
        for (int i=0; i<recent.size(); ++i) {
            const auto &e=recent.at(i);
            const bool expired=model.find(e.key)<0;
            const QStringList values{e.time.toString("HH:mm:ss.zzz"),e.action,e.name,
                                     QString::number(e.key.pid),model.deviceName};
            for (int col=0; col<values.size(); ++col) {
                auto *cell=eventTable->item(i,col);
                if (!cell) {
                    cell=new QTableWidgetItem;
                    cell->setTextAlignment(Qt::AlignCenter);
                    eventTable->setItem(i,col,cell);
                }
                cell->setText(values[col]);
                cell->setToolTip(tip(QString("%1   ·   启动标识 %2\n%3")
                        .arg(timeText(e.time,true),QString::number(e.key.started),expired?"实例已过期":"点击定位此实例")));
                cell->setForeground(expired ? page->palette().placeholderText() : page->palette().text());
            }
        }
    }

    void updateEvents(const Device &d) {
        recent=d.processEvents;
        allEvents->setEnabled(!recent.isEmpty());
        QStringList lines;
        for (int i=0; i<2 && i<recent.size(); ++i) {
            const auto &e=recent.at(i);
            const QString link = model.find(e.key)<0 ? "已过期" : e.exited ? "回看" : "定位";
            const QString line = QString("%1   ·   %2   ·   %3   ·   PID %4   ·   %5")
                .arg(timeText(e.time),e.action,e.name,QString::number(e.key.pid),d.name);
            lines << QString("<a href=\"%1\" style=\"text-decoration:none\">%2&nbsp;&nbsp;"
                             "<span style=\"color:%3\">%4</span></a>")
                .arg(eventLink(e.key),link,page->palette().placeholderText().color().name(),line.toHtmlEscaped());
        }
        events->setText(lines.isEmpty() ? QStringLiteral("暂无事件") : lines.join("<br>\n"));
        if (eventDialog && eventDialog->isVisible()) fillEvents();
    }

    void rememberScroll() {
        auto &v=view();
        v.scroll=table->verticalScrollBar()->value();
        const auto top=proxy.index(table->rowAt(0),Name);
        v.anchor=v.scroll>0 && top.isValid() ? proxy.at(proxy.mapToSource(top).row()).key() : ProcessKey{};
    }

    void refresh(const Device &d, int index) {
        QScopedValueRollback<bool> guard(updating,true);
        if (device>=0) rememberScroll();
        const bool changed=device!=index;
        device=index;
        auto &v=view();
        title->setText(title->fontMetrics().elidedText(d.name,Qt::ElideRight,140)+"   /   进程");
        title->setToolTip(tip(d.name));
        model.update(d,changed);
        updateUsers();
        if (changed) {
            pressedEvent=menuTarget={};
            search->setText(v.search);
            filter->setCurrentIndex(v.status);
            pin->setChecked(v.pinned.pid!=0);
            window->setCurrentIndex(v.window);
            applyFilters();
        }
        updateEvents(d);
        if (d.live && !v.selected.pid && d.collectorPid>0) {
            for (const auto &p : d.processes) {
                if (p.pid==d.collectorPid && !p.exited && !p.uncertain && proxyRow(p.key()).isValid()) {
                    v.selected=p.key();
                    break;
                }
            }
        }
        restoreSelection(!v.selected.pid);
        const auto anchor=proxyRow(v.anchor);
        table->verticalScrollBar()->setValue(anchor.isValid() ? anchor.row() : v.scroll);
    }
};

ProcessPage::ProcessPage(QWidget *parent) : QWidget(parent), ui_(new Impl(this)) {}

void ProcessPage::setWorkspaces(const QStringList &names) {
    ui_->setWorkspaces(names);
}

void ProcessPage::refresh(const Snapshot &snapshot, int currentDevice) {
    if (currentDevice>=0 && currentDevice<snapshot.devices.size())
        ui_->refresh(snapshot.devices.at(currentDevice),currentDevice);
}

QSet<ProcessKey> ProcessPage::tracked(int deviceIndex) const {
    const auto it=ui_->views.constFind(deviceIndex);
    return it==ui_->views.cend() ? QSet<ProcessKey>{} : it->tracking;
}

void ProcessPage::selectProcess(int pid) {
    for (const auto &p : std::as_const(ui_->model.rows)) {
        if (p.pid==pid && !p.exited && !p.uncertain) {
            ui_->jump(p.key());
            break;
        }
    }
}

} // namespace monitor
