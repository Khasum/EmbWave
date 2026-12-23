#include "dashboard_editor.h"

#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QCompleter>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMimeData>
#include <QPainter>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QScrollArea>
#include <QScrollBar>
#include <QTextDocument>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <cmath>
#include <optional>
#include <utility>

namespace monitor::dash {
namespace {

QVBoxLayout *panel(QWidget *owner, int width) {
    owner->setFixedWidth(width);
    auto *outer = new QVBoxLayout(owner);
    outer->setContentsMargins(0,0,0,0);
    auto *frame = new QFrame;
    frame->setObjectName("panel");
    outer->addWidget(frame);
    auto *layout = new QVBoxLayout(frame);
    layout->setContentsMargins(8,8,8,8);
    layout->setSpacing(7);
    return layout;
}

QLabel *label(const QString &text, const char *name = "muted") {
    auto *l = new QLabel(text);
    l->setObjectName(name);
    l->setTextFormat(Qt::PlainText);
    return l;
}

QPushButton *button(const QString &text, const QString &name) {
    auto *b = new QPushButton(text);
    b->setObjectName(name);
    b->setCursor(Qt::PointingHandCursor);
    return b;
}

QString description(const Source &s) {
    QString text = sourceName(s);
    if (s.process.pid > 0)
        text += QString("\nPID %1   ·   启动标识 %2").arg(s.process.pid).arg(s.process.started);
    if (!s.path.isEmpty()) text += "\n" + s.path;
    return Qt::convertFromPlainText(text);
}

QIcon stroke(const QColor &color, bool dashed = false) {
    QPixmap pm(36,22);
    pm.fill(Qt::transparent);
    pm.setDevicePixelRatio(2);
    QPainter p(&pm);
    p.setPen(QPen(color,2,dashed ? Qt::DashLine : Qt::SolidLine));
    p.drawLine(0,5,18,5);
    return QIcon(pm);
}

QIcon wave(const QColor &color) {
    QPixmap pm(28,28);
    pm.fill(Qt::transparent);
    pm.setDevicePixelRatio(2);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(color,1.5,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));
    p.drawPolyline(QPolygonF{{1,9},{4,9},{6,3},{9,11},{11,6},{13,6}});
    return QIcon(pm);
}

class MetricTree final : public QTreeWidget {
public:
    QList<Source> entries;
    int indexOf(const QTreeWidgetItem *item) const {
        if (!item || item->isHidden() || !item->data(0,Qt::UserRole).isValid()) return -1;
        const int i = item->data(0,Qt::UserRole).toInt();
        return i>=0 && i<entries.size() ? i : -1;
    }
protected:
    QStringList mimeTypes() const override { return {mimeType}; }
    Qt::DropActions supportedDropActions() const override { return Qt::CopyAction; }
    QMimeData *mimeData(const QList<QTreeWidgetItem *> &items) const override {
        const int i = indexOf(items.value(0));
        if (i<0) return nullptr;
        auto *data = new QMimeData;
        // Use the full identity. The catalog may change while a drag is in flight.
        data->setData(mimeType,encodeMetric(entries.at(i)));
        return data;
    }
};

} // namespace

struct Library::Impl : QObject {
    Library *owner;
    MetricTree *tree = new MetricTree;
    QLineEdit *search = new QLineEdit;
    QLabel *count = label({});
    QLabel *empty = label("暂无可用指标");
    QPushButton *create = button("＋ 新图","metricNew");
    QPushButton *overlay = button("叠加","metricOverlay");
    std::optional<Chart> selected;
    QHash<QString,QTreeWidgetItem *> groups;
    // One row of indices per device until the process category is expanded.
    // A closed category should not allocate four tree items per process.
    QHash<QTreeWidgetItem *,QList<int>> deferred;
    const QIcon tx = wave(teal), rx = wave(amber), generic = wave(blue);
    QSet<QString> expanded;
    bool filtering = false;

    explicit Impl(Library *page) : QObject(page), owner(page) {
        auto *layout = panel(page,198);
        auto *top = new QHBoxLayout;
        top->addWidget(label("指标库","section"),1);
        top->addWidget(count);
        layout->addLayout(top);
        search->setObjectName("metricSearch");
        search->setClearButtonEnabled(true);
        search->setPlaceholderText("搜索设备、进程或指标");
        layout->addWidget(search);
        tree->setObjectName("metricTree");
        tree->setHeaderHidden(true);
        tree->setUniformRowHeights(true);
        tree->setIndentation(14);
        tree->setTextElideMode(Qt::ElideMiddle);
        tree->setFrameShape(QFrame::NoFrame);
        tree->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        tree->setIconSize(QSize(14,14));
        tree->setStyleSheet("QTreeView{outline:0;} QTreeView::item{height:23px; border-radius:3px;}"
                            "QTreeView::item:hover{background:palette(alternate-base);}"
                            "QTreeView::item:selected{background:palette(highlight);color:palette(text);}");
        tree->setDragDropMode(QAbstractItemView::DragOnly);
        tree->setDefaultDropAction(Qt::CopyAction);
        layout->addWidget(tree,1);
        empty->setAlignment(Qt::AlignCenter);
        layout->addWidget(empty,1);
        layout->addWidget(label("拖入空白处或已有图表"));
        auto *actions = new QHBoxLayout;
        actions->addWidget(create,1);
        actions->addWidget(overlay,1);
        layout->addLayout(actions);
        connect(tree,&QTreeWidget::currentItemChanged,this,[this]{ updateActions(); });
        connect(tree,&QTreeWidget::itemExpanded,this,[this](QTreeWidgetItem *item) {
            populate(item);
        });
        connect(tree,&QTreeWidget::itemActivated,this,[this](QTreeWidgetItem *item){
            if (tree->indexOf(item)>=0) submit(false);
        });
        connect(search,&QLineEdit::textChanged,this,[this]{
            if (!filtering) rememberGroups();
            filter();
        });
        connect(create,&QPushButton::clicked,this,[this]{ submit(false); });
        connect(overlay,&QPushButton::clicked,this,[this]{ submit(true); });
        filter();
    }

    void submit(bool asOverlay) {
        const int i = tree->indexOf(tree->currentItem());
        if (i<0 || !owner->addMetric) return;
        const auto source = tree->entries.at(i);
        owner->addMetric(source,asOverlay);
    }

    void updateActions() {
        const int i = tree->indexOf(tree->currentItem());
        create->setEnabled(i>=0);
        const QString error = i<0 ? "请先选择指标" : !selected ? "请先选择图表" :
            addError(*selected,tree->entries.at(i));
        overlay->setEnabled(error.isEmpty());
        overlay->setToolTip(error.isEmpty() ? "叠加至选中的图表" : error);
    }

    void rememberGroups() {
        expanded.clear();
        for (auto it=groups.cbegin(); it!=groups.cend(); ++it)
            if (it.value()->isExpanded()) expanded.insert(it.key());
    }

    QTreeWidgetItem *leaf(QTreeWidgetItem *parent, int index, const QString &name,
                          const QString &category) {
        const auto &s = tree->entries.at(index);
        auto *item = new QTreeWidgetItem(parent,{name});
        item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsDragEnabled);
        item->setIcon(0,s.kind==Kind::Tx ? tx : s.kind==Kind::Rx ? rx : generic);
        item->setToolTip(0,description(s));
        item->setData(0,Qt::UserRole,index);
        item->setData(0,Qt::UserRole+1,category+" "+sourceName(s)+" "+s.path);
        return item;
    }

    void populate(QTreeWidgetItem *parent, const Source &last = {}) {
        const auto indices = deferred.take(parent);
        for (const int i : indices) {
            const auto &s = tree->entries.at(i);
            const auto id = s.device+"/proc/"+QString::number(s.process.pid)+"/"+QString::number(s.process.started);
            auto *branch = groups.value(id);
            if (!branch) {
                const auto text = QString("%1 · %2").arg(s.object,QString::number(s.process.pid));
                branch = new QTreeWidgetItem(parent,{text});
                branch->setFlags(Qt::ItemIsEnabled);
                branch->setToolTip(0,Qt::convertFromPlainText(text));
                groups.insert(id,branch);
                if (expanded.contains(id)) branch->setExpanded(true);
            }
            auto *item = leaf(branch,i,metricName(s.kind),"进程");
            if (!last.device.isEmpty() && sameSource(last,s)) tree->setCurrentItem(item);
        }
    }

    int match(QTreeWidgetItem *parent, const QStringList &terms) {
        int n = 0;
        for (int i=0; i<parent->childCount(); ++i) {
            auto *item = parent->child(i);
            int matches;
            if (item->childCount()) matches = match(item,terms);
            else if (auto it = deferred.constFind(item); it != deferred.cend()) matches = int(it->size());
            else {
                const QString haystack = item->data(0,Qt::UserRole+1).toString();
                matches = std::all_of(terms.begin(),terms.end(),[&](const QString &word) {
                    return haystack.contains(word,Qt::CaseInsensitive);
                });
            }
            item->setHidden(!matches);
            n += matches;
        }
        return n;
    }

    void filter() {
        const auto terms = search->text().simplified().split(' ',Qt::SkipEmptyParts);
        filtering = !terms.isEmpty();
        if (filtering) {
            const auto pending = deferred.keys();
            for (auto *branch : pending) populate(branch);
        }
        const int n = match(tree->invisibleRootItem(),terms);
        for (auto it=groups.cbegin(); it!=groups.cend(); ++it) {
            if (!it.value()->isHidden()) it.value()->setExpanded(filtering || expanded.contains(it.key()));
        }
        empty->setText(filtering ? "没有匹配的指标" : "暂无可用指标");
        empty->setVisible(n==0);
        tree->setVisible(n!=0);
        count->setText(QString("%1 项").arg(n));
        updateActions();
    }

    void clear() {
        const QSignalBlocker block(tree);
        deferred.clear();
        groups.clear();
        tree->clear();
        tree->entries = {};
    }

    void rebuild(QList<Source> sources) {
        if (!filtering) rememberGroups();
        const auto oldGroups = groups.keys();
        const int scroll = tree->verticalScrollBar()->value();
        const auto last = tree->entries.value(tree->indexOf(tree->currentItem()));
        tree->setUpdatesEnabled(false);
        clear();
        tree->entries = sources;
        auto group = [&](QTreeWidgetItem *parent,const QString &id,const QString &text,bool open) {
            if (auto *found=groups.value(id)) return found;
            auto *item = new QTreeWidgetItem(parent,{text});
            item->setFlags(Qt::ItemIsEnabled);
            item->setToolTip(0,Qt::convertFromPlainText(text));
            groups.insert(id,item);
            if (open && !oldGroups.contains(id)) expanded.insert(id);
            return item;
        };
        for (int i=0; i<sources.size(); ++i) {
            const auto &s = sources.at(i);
            const auto key = s.device;
            const bool open = key==sources.first().device || key==sources.last().device;
            auto *root = group(tree->invisibleRootItem(),key,s.alias,open);
            auto *branch = root;
            if (processKind(s.kind)) {
                auto *proc = group(root,key+"/proc","进程",false);
                proc->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
                deferred[proc].append(i);
                continue;
            }
            QString name = metricName(s.kind);
            QString category;
            if (networkKind(s.kind)) {
                category = "网络";
                auto *net = group(root,key+"/net",category,true);
                branch = group(net,key+"/net/"+s.object,s.object,net->childCount()==0);
            } else if (s.kind==Kind::Core) {
                category = "分核 CPU";
                branch = group(root,key+"/core",category,false);
                name = s.object;
            }
            auto *item = leaf(branch,i,name,category);
            if (!last.device.isEmpty() && sameSource(last,s)) tree->setCurrentItem(item);
        }
        // Populate before filter() iterates groups: expansion can insert more groups.
        const auto pending = deferred.keys();
        for (auto *branch : pending) {
            const auto &source = sources.at(deferred.constFind(branch)->first());
            if (filtering || expanded.contains(source.device+"/proc")) populate(branch,last);
        }
        filter();
        tree->verticalScrollBar()->setValue(scroll);
        tree->setUpdatesEnabled(true);
    }
};

Library::Library(QWidget *parent) : QWidget(parent), ui_(new Impl(this)) {}

void Library::releaseCatalog() {
    ui_->selected.reset();
    ui_->clear();
}

void Library::display(const QList<Source> &sources, const Chart *selected) {
    if (selected) ui_->selected = *selected;
    else ui_->selected.reset();
    if (sources!=ui_->tree->entries) ui_->rebuild(sources);
    else ui_->updateActions();
}

struct Inspector::Impl : QObject {
    Inspector *owner;
    QLabel *empty = label("选择图表后可编辑属性。");
    QScrollArea *scroll = new QScrollArea;
    QWidget *fields = new QWidget;
    QLineEdit *title = new QLineEdit;
    QComboBox *window = new QComboBox, *unit = new QComboBox;
    QLabel *unitLabel = label("单位");
    QCheckBox *legend = new QCheckBox("显示图例"), *grid = new QCheckBox("显示网格");
    QCheckBox *automatic = new QCheckBox("自动范围");
    QWidget *range = new QWidget;
    QLineEdit *low = new QLineEdit, *high = new QLineEdit;
    QLabel *error = label({},"chartError");
    QListWidget *series = new QListWidget;
    QPushButton *remove = button("移除","chartRemoveSeries");
    QList<QPushButton *> colors;
    QPushButton *custom = button("…","chartCustomColor");
    QComboBox *source = new QComboBox;
    QLabel *identity = label({});
    QPushButton *rebind = button("确认替换","chartRebind");
    QPushButton *erase = button("删除图表","chartDelete");
    int selected = -1;
    bool syncing = false, valid = true;
    Chart chart;
    QList<Source> entries, choices;
    bool pending = false;

    explicit Impl(Inspector *page) : QObject(page), owner(page) {
        auto *layout = panel(page,228);
        auto *top = new QHBoxLayout;
        top->addWidget(label("图表属性","section"),1);
        top->addWidget(erase);
        erase->setStyleSheet("QPushButton {padding:2px 6px;}");
        layout->addLayout(top);
        empty->setAlignment(Qt::AlignLeft | Qt::AlignTop);
        layout->addWidget(empty,1);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setWidgetResizable(true);
        scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        scroll->setWidget(fields);
        fields->setAutoFillBackground(false);
        scroll->viewport()->setAutoFillBackground(false);
        layout->addWidget(scroll,1);

        auto *form = new QVBoxLayout(fields);
        form->setContentsMargins(0,0,3,0);
        form->setSpacing(7);
        auto row = [&](QWidget *left, QWidget *right, bool stretchLeft = false){
            auto *line = new QHBoxLayout;
            line->addWidget(left,stretchLeft ? 1 : 0);
            line->addWidget(right,1);
            form->addLayout(line);
        };
        title->setObjectName("chartTitle");
        title->setMaxLength(64);
        title->setPlaceholderText("图表标题");
        row(label("标题"),title);

        window->setObjectName("chartWindow");
        for (int seconds : {10,30,60}) window->addItem(QString("最近 %1 秒").arg(seconds),seconds);
        row(label("时间"),window);
        unit->setObjectName("chartUnit");
        unit->addItem("自动",QString());
        unit->addItem("MB/s","MB/s");
        unit->addItem("Mbit/s","Mbit/s");
        row(unitLabel,unit);

        automatic->setObjectName("chartAuto");
        row(label("纵轴"),automatic);
        auto *axis = new QHBoxLayout(range);
        axis->setContentsMargins(0,0,0,0);
        low->setObjectName("chartLow");
        high->setObjectName("chartHigh");
        low->setPlaceholderText("下限");
        high->setPlaceholderText("上限");
        low->setAccessibleName("纵轴下限");
        high->setAccessibleName("纵轴上限");
        axis->addWidget(low,1);
        axis->addWidget(label("至"));
        axis->addWidget(high,1);
        form->addWidget(range);
        error->setWordWrap(true);
        error->setStyleSheet("color:#db6253;");
        form->addWidget(error);
        legend->setObjectName("chartLegend");
        grid->setObjectName("chartGrid");
        for (auto *toggle : {automatic,legend,grid})
            toggle->setStyleSheet("QCheckBox::indicator:unchecked {background:palette(alternate-base);"
                                  "border:1px solid palette(mid);border-radius:2px;}");
        row(legend,grid,true);
        form->addSpacing(3);
        auto *caption = new QHBoxLayout;
        caption->addWidget(label("曲线","section"),1);
        caption->addWidget(remove);
        remove->setStyleSheet("QPushButton {padding:2px 6px;}");
        form->addLayout(caption);
        series->setObjectName("chartSeries");
        series->setIconSize(QSize(18,11));
        series->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        series->setTextElideMode(Qt::ElideMiddle);
        series->setStyleSheet("QListView{border:1px solid palette(mid); border-radius:3px; outline:0;}"
                              "QListView::item{height:26px; padding:0 3px;}"
                              "QListView::item:selected{background:palette(highlight);color:palette(text);}");
        form->addWidget(series);
        auto *swatches = new QHBoxLayout;
        swatches->setSpacing(4);
        for (QColor color : {teal,amber,blue,violet,QColor("#fc7584"),QColor("#81ce67")}) {
            auto *b = button({},QString("chartColor%1").arg(colors.size()));
            b->setFixedSize(22,22);
            b->setProperty("color",color);
            b->setAccessibleName("曲线颜色 "+color.name());
            b->setToolTip(b->accessibleName());
            b->setStyleSheet(QString("QPushButton{background:%1;color:#081422;border:0;padding:0;"
                                     "font-weight:600;} QPushButton:hover{border:2px solid palette(text);}")
                                 .arg(color.name()));
            colors << b;
            swatches->addWidget(b);
            connect(b,&QPushButton::clicked,this,[this,color]{ setColor(color); });
        }
        custom->setFixedSize(26,22);
        custom->setStyleSheet("QPushButton{padding:0;}");
        custom->setToolTip("自定义曲线颜色");
        swatches->addWidget(custom);
        swatches->addStretch();
        form->addLayout(swatches);
        form->addSpacing(3);

        source->setObjectName("chartSource");
        source->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        source->setMinimumContentsLength(5);
        source->setEditable(true);
        source->setInsertPolicy(QComboBox::NoInsert);
        source->setMaxVisibleItems(12);
        source->completer()->setFilterMode(Qt::MatchContains);
        source->completer()->setCompletionMode(QCompleter::PopupCompletion);
        source->completer()->setCaseSensitivity(Qt::CaseInsensitive);
        source->view()->setMinimumWidth(360);
        source->completer()->popup()->setMinimumWidth(360);
        form->addWidget(label("替换所选曲线的数据源"));
        form->addWidget(source);
        identity->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        form->addWidget(identity);
        form->addWidget(rebind);
        form->addStretch();

        connect(title,&QLineEdit::textChanged,this,[this]{ edit(); });
        for (auto *input : {low,high}) connect(input,&QLineEdit::textChanged,this,[this]{ edit(); });
        for (auto *toggle : {automatic,legend,grid}) connect(toggle,&QCheckBox::toggled,this,[this]{ edit(); });
        connect(window,&QComboBox::currentIndexChanged,this,[this]{ edit(); });
        connect(unit,&QComboBox::currentIndexChanged,this,[this]{ edit(); });
        connect(erase,&QPushButton::clicked,this,[this]{ if (owner->removeChart) owner->removeChart(); });
        connect(remove,&QPushButton::clicked,this,[this]{
            if (series->currentRow()<0 || chart.sources.size()<=1) return;
            auto next = chart;
            next.sources.removeAt(series->currentRow());
            publish(next);
        });
        connect(series,&QListWidget::currentRowChanged,this,[this]{
            if (syncing) return;
            showColor();
            updateChoices(false);
        });
        connect(custom,&QPushButton::clicked,this,[this]{
            const int row = series->currentRow();
            if (row<0) return;
            const auto target = chart.sources.at(row);
            const auto color = QColorDialog::getColor(target.color,owner,"曲线颜色");
            if (color.isValid() && row==series->currentRow() && chart.sources.value(row)==target)
                setColor(color);
        });
        connect(source,&QComboBox::currentTextChanged,this,[this]{ if (!syncing) checkChoice(); });
        connect(source,&QComboBox::currentIndexChanged,this,[this]{ if (!syncing) checkChoice(); });
        connect(rebind,&QPushButton::clicked,this,[this]{
            const int i = choice(), row = series->currentRow();
            if (i<0 || row<0) return;
            auto next = chart;
            auto metric = entries.at(i);
            metric.color = chart.sources.at(row).color;
            next.sources[row] = metric;
            publish(next);
        });
        show(-1,nullptr,{});
    }

    void setValid(const QString &message) {
        error->setText(message);
        error->setVisible(!message.isEmpty());
        if (valid==message.isEmpty()) return;
        valid = message.isEmpty();
        if (owner->validityChanged) owner->validityChanged(valid);
    }

    void publish(Chart next) {
        if (chart==next) return;
        if (!chart.sources.isEmpty() && !next.sources.isEmpty() && !next.automatic) {
            const auto factor=scaleTo(chart.sources.first().kind,next.sources.first().kind);
            next.low*=factor;
            next.high*=factor;
        }
        if (owner->chartChanged) owner->chartChanged(next);
    }

    void edit() {
        if (syncing || selected<0) return;
        auto next = chart;
        const auto text = title->text().trimmed();
        next.legend = legend->isChecked();
        next.grid = grid->isChecked();
        next.seconds = window->currentData().toInt();
        next.automatic = automatic->isChecked();
        next.unit = unit->currentData().toString();
        range->setVisible(!next.automatic);
        QString message;
        if (text.isEmpty()) message = "请输入图表标题";
        else next.title = text;
        if (!next.automatic) {
            bool lo, hi;
            double a = low->text().toDouble(&lo), b = high->text().toDouble(&hi);
            if (!unit->isHidden()) {
                // An adaptive scale would change the meaning of manual bounds.
                QSignalBlocker guard(unit);
                if (next.unit.isEmpty()) {
                    next.unit = "MB/s";
                    unit->setCurrentIndex(unit->findData(next.unit));
                }
                if (lo && hi && !chart.automatic && chart.unit!=next.unit) {
                    const double factor = next.unit=="Mbit/s" ? 8. : .125;
                    const QSignalBlocker guardLow(low), guardHigh(high);
                    a *= factor;
                    b *= factor;
                    low->setText(QString::number(a,'g',14));
                    high->setText(QString::number(b,'g',14));
                }
            }
            if (!lo || !hi || !std::isfinite(a) || !std::isfinite(b) ||
                std::abs(a)>1e12 || std::abs(b)>1e12) message = "请输入 ±10¹² 范围内的数值";
            else if (a>=b) message = "纵轴上限须高于下限";
            else { next.low = a; next.high = b; }
        }
        setValid(message);
        publish(next);
    }

    void showColor() {
        const auto color = chart.sources.value(series->currentRow()).color;
        for (auto *b : colors)
            b->setText(b->property("color").value<QColor>()==color ? "✓" : "");
        custom->setToolTip("自定义曲线颜色  "+color.name());
    }

    void setColor(const QColor &color) {
        const int row = series->currentRow();
        if (row<0) return;
        auto next = chart;
        next.sources[row].color = color;
        publish(next);
    }

    int choice() const {
        const int row = series->currentRow();
        const int current = source->currentIndex();
        // Text can be a partial search. Only an exact, explicitly chosen
        // catalog entry may replace a saved process instance.
        if (row<0 || current<0 || source->currentText()!=source->itemText(current)) return -1;
        const int index = source->currentData().toInt();
        if (index<0 || index>=choices.size() || sameSource(chart.sources.at(row),choices.at(index))) return -1;
        for (int i=0; i<entries.size(); ++i)
            if (sameSource(entries.at(i),choices.at(index))) return i;
        return -1;
    }

    void checkChoice() {
        const int i = choice();
        rebind->setEnabled(i>=0);
        source->setToolTip(source->itemData(source->currentIndex(),Qt::ToolTipRole).toString());
        // A long combo box label can hide either the host or the PID. Expose
        // the instance the user is about to confirm, even at compact widths.
        const auto item = i>=0 ? entries.at(i) : chart.sources.value(series->currentRow());
        identity->setVisible(item.process.pid>0);
        if (item.process.pid>0) {
            const auto target = identity->fontMetrics().elidedText(item.alias+" / "+item.object,Qt::ElideMiddle,190);
            identity->setText(QString("%1\n%2  ·  PID %3\n启动标识 %4")
                .arg(target,metricName(item.kind),QString::number(item.process.pid),QString::number(item.process.started)));
            identity->setToolTip(description(item));
        }
    }

    void updateChoices(bool keep) {
        QScopedValueRollback<bool> lock(syncing,true);
        const int row = series->currentRow();
        if (row<0) return;
        const auto &target = chart.sources.at(row);
        Chart remaining = chart;
        remaining.sources.removeAt(row);
        const auto old = keep && source->currentIndex()>=0 ?
            choices.value(source->currentData().toInt()) : target;
        const auto typed = source->currentText();
        const bool searching = keep && source->lineEdit()->hasFocus() &&
                               typed!=source->itemText(source->currentIndex());
        choices.clear();
        source->clear();
        int selectedIndex = -1;
        for (const auto &candidate : std::as_const(entries)) {
            if (!compatible(target.kind,candidate.kind) ||
                !addError(remaining,candidate).isEmpty()) continue;
            const int i = int(choices.size());
            choices.append(candidate);
            source->addItem(sourceName(candidate),i);
            source->setItemData(i,description(candidate),Qt::ToolTipRole);
            if (sameSource(old,candidate)) selectedIndex = i;
        }
        source->setCurrentIndex(selectedIndex);
        if (searching) source->setEditText(typed);
        source->lineEdit()->setPlaceholderText(choices.isEmpty() ? "暂无可替换的数据源" : "搜索同量纲数据源");
        source->setEnabled(!choices.isEmpty());
        checkChoice();
    }

    void show(int index, const Chart *current, const QList<Source> &catalog) {
        QScopedValueRollback<bool> lock(syncing,true);
        const bool reset = selected!=index;
        selected = index;
        const bool active = current && !current->sources.isEmpty();
        empty->setVisible(!active);
        scroll->setVisible(active);
        erase->setVisible(active);
        if (!active) {
            chart = {};
            if (!entries.isEmpty()) {
                pending = false;
                entries = {};
                choices = {};
                series->clear();
                source->clear();
                identity->clear();
                identity->setToolTip({});
                source->setToolTip({});
            }
            setValid({});
            return;
        }

        const auto before = chart;
        chart = *current;
        const bool network = networkKind(chart.sources.first().kind);
        unitLabel->setVisible(network);
        unit->setVisible(network);
        const bool longWindow = std::all_of(chart.sources.cbegin(),chart.sources.cend(),
            [](const Source &s){ return processKind(s.kind); });
        if (longWindow && window->count()==3) window->addItem("最近 10 分钟",600);
        if (!longWindow && window->count()>3) window->removeItem(3);
        window->setCurrentIndex(window->findData(chart.seconds));
        unit->setCurrentIndex(unit->findData(chart.unit));
        legend->setChecked(chart.legend);
        grid->setChecked(chart.grid);
        automatic->setChecked(chart.automatic);
        range->setVisible(!chart.automatic);
        // Preserve the edit cursor, partial numbers and validation feedback
        // when a fresh measurement repaints the same chart.
        if (reset || (before.title!=chart.title && title->text().trimmed()!=chart.title))
            title->setText(chart.title);
        if (reset || (before.low!=chart.low && low->text().toDouble()!=chart.low))
            low->setText(QString::number(chart.low,'g',14));
        if (reset || (before.high!=chart.high && high->text().toDouble()!=chart.high))
            high->setText(QString::number(chart.high,'g',14));
        if (reset) setValid({});
        const bool linesChanged = reset || before.sources!=chart.sources;
        if (linesChanged) {
            int row = reset ? 0 : series->currentRow();
            if (!reset && before.sources.size()<chart.sources.size()) row = int(chart.sources.size())-1;
            series->clear();
            for (int i=0; i<chart.sources.size(); ++i) {
                const auto &s = chart.sources.at(i);
                QString name = sourceName(s);
                if (networkKind(s.kind))
                    name = QString("%1 · %2 %3").arg(s.alias,s.object.isEmpty() ? "当前网卡" : s.object,
                                                   s.kind==Kind::Tx ? "TX" : "RX");
                else if (s.process.pid>0)
                    name = QString("%1 · %2 · %3").arg(s.alias,s.object,QString::number(s.process.pid));
                auto *item = new QListWidgetItem(stroke(s.color,i>0),name,series);
                item->setToolTip(description(s));
            }
            series->setFixedHeight(26*std::min(3,series->count())+2);
            series->setCurrentRow(std::clamp(row,0,series->count()-1));
            remove->setEnabled(series->count()>1);
            remove->setToolTip(series->count()>1 ? "移除选中的曲线" : "只剩一条曲线，可删除图表");
            showColor();
        }
        const bool changed = entries!=catalog;
        entries = catalog;
        const bool popup = source->view()->isVisible() || source->completer()->popup()->isVisible();
        pending = pending || changed;
        if (linesChanged || (pending && !popup)) {
            pending = false;
            updateChoices(!linesChanged);
        }
    }
};

Inspector::Inspector(QWidget *parent) : QWidget(parent), ui_(new Impl(this)) {}

void Inspector::display(int selected, const Chart *chart, const QList<Source> &sources) {
    ui_->show(selected,chart,sources);
}

bool Inspector::valid() const { return ui_->valid; }

} // namespace monitor::dash
