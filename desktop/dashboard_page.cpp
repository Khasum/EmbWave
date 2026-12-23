#include "dashboard_canvas.h"
#include "dashboard_editor.h"
#include "sample_period.h"

#include <QComboBox>
#include <QTextDocument>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QShortcut>
#include <QTimer>
#include <QVBoxLayout>
#include <optional>

namespace monitor {
using namespace dash;

namespace {
QPushButton *button(const QString &label,const char *name) {
    auto *b=new QPushButton(label);
    b->setObjectName(name);
    return b;
}

const Device *findDevice(const Snapshot &snapshot,const QString &id) {
    for (const auto &d:snapshot.devices)
        if (deviceId(d)==id) return &d;
    return nullptr;
}

// Resolve templates only on an explicit save. A saved network chart must
// keep the chosen interface even if the device overview switches to another.
void pinSources(Book &book,const Snapshot &snapshot) {
    for (auto &ws:book.workspaces) for (auto &chart:ws.charts) for (auto &s:chart.sources) {
        const auto *d=findDevice(snapshot,s.device);
        if (!d) continue;
        s.alias=d->name;
        if (networkKind(s.kind) && s.object.isEmpty()) s.object=d->interfaceName;
        if (!processKind(s.kind) || s.collector || s.process.pid==d->collectorPid) continue;
        for (const auto &p:d->processes) {
            if (p.key()!=s.process) continue;
            s.object=p.name;
            if (!p.path.isEmpty() && !p.path.endsWith("/embwave-collector")) s.path=p.path;
            break;
        }
    }
}
}

struct DashboardPage::Impl final : QObject {
    DashboardPage *page;
    Snapshot snapshot;
    QString file, loadError;
    Book book;
    std::optional<Workspace> draft;
    Workspace baseline;
    bool creating=false, initialized=false, customized=false, updating=false;
    int selected=-1;
    QList<Source> metrics;
    Canvas *canvas=new Canvas;
    Library *library=new Library;
    Inspector *inspector=new Inspector;
    QComboBox *selector=new QComboBox;
    QComboBox *horizon=new QComboBox;
    QLabel *notice=new QLabel;
    QPushButton *create=button("＋ 新建","workspaceNew");
    QPushButton *rename=button("重命名","workspaceRename");
    QPushButton *remove=button("删除","workspaceDelete");
    QPushButton *edit=button("编辑布局","editDashboard");
    QPushButton *cancel=button("取消","dashboardCancel");
    QPushButton *saveButton=button("保存布局","primary");
    QTimer hintTimer;

    explicit Impl(DashboardPage *parent):QObject(parent),page(parent) {
        auto *root=new QVBoxLayout(page);
        root->setContentsMargins(0,0,0,0);
        root->setSpacing(8);
        auto *bar=new QHBoxLayout;
        selector->setObjectName("workspaceSelector");
        selector->setMinimumContentsLength(9);
        selector->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        selector->setMinimumWidth(178);
        selector->setMaximumWidth(286);
        selector->setPlaceholderText("未创建工作区");
        selector->setStyleSheet("QComboBox { font-size:15px; font-weight:600; }");
        bar->addWidget(selector,2);
        notice->setObjectName("workspaceHint");
        notice->setTextFormat(Qt::PlainText);
        notice->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        bar->addWidget(notice,3);
        horizon->setObjectName("dashboardHorizon");
        horizon->addItem("各图时间窗",0);
        for (int seconds:{10,30,60}) horizon->addItem(QString("统一 %1 秒").arg(seconds),seconds);
        horizon->setMinimumWidth(124);
        horizon->setToolTip("临时联动所有图表。切换工作区或编辑布局时恢复各图设置。");
        bar->addWidget(horizon);
        connect(horizon,&QComboBox::currentIndexChanged,this,[this]{draw();});
        for (auto *b:{create,rename,remove,edit,cancel,saveButton}) bar->addWidget(b);
        root->addLayout(bar);
        auto *body=new QHBoxLayout;
        body->setSpacing(8);
        body->addWidget(library);
        body->addWidget(canvas,1);
        body->addWidget(inspector);
        root->addLayout(body,1);
        hintTimer.setSingleShot(true);
        connect(&hintTimer,&QTimer::timeout,this,[this]{hint();});
        connect(create,&QPushButton::clicked,this,[this]{newWorkspace();});
        connect(rename,&QPushButton::clicked,this,[this]{renameWorkspace();});
        connect(remove,&QPushButton::clicked,this,[this]{deleteWorkspace();});
        connect(edit,&QPushButton::clicked,this,[this]{begin();});
        connect(cancel,&QPushButton::clicked,this,[this]{discard();});
        connect(saveButton,&QPushButton::clicked,this,[this]{commit();});
        auto *shortcut=new QShortcut(QKeySequence::Save,page);
        shortcut->setContext(Qt::WidgetWithChildrenShortcut);
        connect(shortcut,&QShortcut::activated,saveButton,&QPushButton::click);
        connect(selector,&QComboBox::activated,this,[this](int index) {
            selector->setCurrentIndex(book.active);
            page->activate(index);
        });
        canvas->selectedChart=[this](int index) {
            if (!draft || updating || selected==index) return;
            if (!inspector->valid()) {hint("请先修正图表属性"); return;}
            selected=index;
            draw();
        };
        canvas->moveChart=[this](int index,QRect area) {
            if (!draft || !inRange(index) || !fits(*draft,area,index)) return;
            draft->charts[index].rect=area;
            draw();
        };
        canvas->removeChart=[this](int index){removeChart(index);};
        canvas->dropMetric=[this](const Source &s,int index,QPoint point) {
            // Never trust a drag payload as a device or process identity.
            auto it=std::find_if(metrics.cbegin(),metrics.cend(),[&](const Source &item){return sameSource(s,item);});
            if (it==metrics.cend()) { hint("指标已失效，请刷新后重试"); return; }
            add(*it,index,point);
        };
        library->addMetric=[this](const Source &s,bool overlay) {
            add(s,overlay?selected:-1);
        };
        inspector->chartChanged=[this](const Chart &c){
            if (updating || !draft || !inRange(selected)) return;
            auto &target=draft->charts[selected];
            const auto geometry=target.rect;
            target=c;
            target.rect=geometry;
            draw();
        };
        inspector->removeChart=[this]{removeChart(selected);};
        inspector->validityChanged=[this](bool valid){saveButton->setEnabled(valid);};
    }

    bool hasWorkspace() const {return book.active>=0 && book.active<book.workspaces.size();}
    const Workspace &current() const {
        static const Workspace empty;
        if (draft) return *draft;
        return hasWorkspace() ? book.workspaces.at(book.active) : empty;
    }
    bool inRange(int i) const {return i>=0 && i<current().charts.size();}
    bool dirty() const {
        return draft && (creating || !inspector->valid() || *draft!=baseline);
    }
    void hint(const QString &message={}) {
        hintTimer.stop();
        auto text=message;
        if (!message.isEmpty()) hintTimer.start(5000);
        else if (!loadError.isEmpty()) text=loadError;
        else if (draft) text="编辑中    ·    拖动标题移动，拖动右下角缩放";
        else if (hasWorkspace()) text=QString("%1 张图表    ·    接收时间近似对齐").arg(current().charts.size());
        else text="新建工作区，开始添加图表";
        notice->setToolTip(Qt::convertFromPlainText(text));
        notice->setText(text);
    }
    void controls() {
        const bool editing=draft.has_value();
        selector->clear();
        selector->addItems(page->workspaceNames());
        if (creating) selector->addItem(draft->name);
        selector->setCurrentIndex(creating ? selector->count()-1 : hasWorkspace()?book.active:-1);
        selector->setToolTip(Qt::convertFromPlainText(current().name));
        selector->setEnabled(!creating && hasWorkspace());
        {
            const QSignalBlocker block(horizon);
            horizon->setCurrentIndex(0);
            horizon->setVisible(!editing && !current().charts.isEmpty());
            const bool allProcesses=std::all_of(current().charts.cbegin(),current().charts.cend(),[](const Chart &c){
                return !c.sources.isEmpty() && std::all_of(c.sources.cbegin(),c.sources.cend(),
                    [](const Source &s){return processKind(s.kind);});
            });
            if (allProcesses && horizon->count()==4) horizon->addItem("统一 10 分钟",600);
            if (!allProcesses && horizon->count()==5) horizon->removeItem(4);
        }
        for (auto *b:{edit,rename,remove,create}) b->setVisible(!editing);
        for (auto *b:{edit,rename,remove}) b->setEnabled(hasWorkspace());
        create->setEnabled(book.workspaces.size()<maxWorkspaces);
        for (auto *b:{saveButton,cancel}) b->setVisible(editing);
        library->setVisible(editing);
        inspector->setVisible(editing);
        page->setProperty("editing",editing);
        if (page->editingChanged) page->editingChanged(editing);
        hint();
    }
    void draw() {
        if (updating) return;
        QScopedValueRollback<bool> lock(updating,true);
        if (!inRange(selected)) selected=current().charts.isEmpty()?-1:0;
        page->setProperty("chartCount",int(current().charts.size()));
        page->setProperty("selectedChart",selected);
        if (draft) {
            const Chart *c=inRange(selected) ? &current().charts.at(selected) : nullptr;
            library->display(metrics,c);
            inspector->display(selected,c,metrics);
            saveButton->setEnabled(inspector->valid());
        } else {
            // Reset incomplete edits, even when the same chart is reopened.
            inspector->display(-1,nullptr,{});
        }
        if (const int seconds=horizon->currentData().toInt(); !draft && seconds>0) {
            auto linked=current();
            for (auto &chart:linked.charts) chart.seconds=seconds;
            canvas->display(linked,snapshot,false,selected);
        } else canvas->display(current(),snapshot,draft.has_value(),selected);
        if (page->trackingChanged) page->trackingChanged();
    }
    void refresh(const Snapshot &next) {
        const bool added=next.devices.size()>snapshot.devices.size();
        snapshot=next;
        if (!initialized || (added && !customized && !draft)) {
            const int active=book.active;
            book=defaults(snapshot);
            if (active<book.workspaces.size()) book.active=active;
            initialized=true;
            controls();
        }
        if (page->parentWidget() && page->isHidden() && !draft) {
            // Keep saved subscriptions current while the overview is active,
            // including a collector whose PID changed after reconnect.
            if (page->trackingChanged) page->trackingChanged();
            return;
        }
        if (draft) metrics=catalog(snapshot);
        draw();
    }
    void startEdit(Workspace ws,bool isNew) {
        for (auto &c:ws.charts) for (auto &s:c.sources)
            if (networkKind(s.kind) && s.object.isEmpty())
                if (const auto *d=findDevice(snapshot,s.device)) s.object=d->interfaceName;
        baseline=ws;
        draft=std::move(ws);
        creating=isNew;
        selected=0;
        metrics=catalog(snapshot);
        controls();
        draw();
    }
    void begin() {
        if (!draft && hasWorkspace()) startEdit(current(),false);
    }
    void discard() {
        draft.reset();
        baseline={};
        creating=false;
        metrics = {};
        library->releaseCatalog();
        selected=0;
        controls();
        draw();
    }
    bool write(Book next) {
        if (!loadError.isEmpty() && QMessageBox::warning(page,"工作区文件不可读",
            loadError+"\n是否用当前工作区替换原文件？",QMessageBox::Yes|QMessageBox::No,
            QMessageBox::No)!=QMessageBox::Yes) return false;
        pinSources(next,snapshot);
        QString error;
        if (!dash::save(file,next,error)) {
            QMessageBox::warning(page,"工作区未保存",Qt::convertFromPlainText(error));
            return false;
        }
        book=std::move(next);
        loadError.clear();
        customized=true;
        discard();
        if (page->workspacesChanged) page->workspacesChanged();
        return true;
    }
    bool commit() {
        if (!draft || !inspector->valid()) {hint("请先修正图表属性"); return false;}
        auto next=book;
        if (creating) {
            next.active=next.workspaces.size();
            next.workspaces.append(*draft);
        } else next.workspaces[next.active]=*draft;
        if (!write(std::move(next))) return false;
        hint("布局已保存");
        return true;
    }
    bool leave() {
        if (!draft) return true;
        if (!dirty()) {discard();return true;}
        QMessageBox box(QMessageBox::Question,"未保存的布局","离开前保存当前工作区的修改？",QMessageBox::NoButton,page);
        auto *save=box.addButton("保存",QMessageBox::AcceptRole);
        auto *abandon=box.addButton("放弃修改",QMessageBox::DestructiveRole);
        auto *stay=box.addButton("留在此页",QMessageBox::RejectRole);
        box.setDefaultButton(stay);
        box.setEscapeButton(stay);
        box.exec();
        if (box.clickedButton()==save) return commit();
        if (box.clickedButton()==abandon) {discard(); return true;}
        return false;
    }
    QString askName(int index=-1) {
        QInputDialog box(page);
        box.setWindowTitle(index<0 ? "新建工作区" : "重命名工作区");
        box.setLabelText("工作区名称");
        box.setOkButtonText(index<0 ? "新建" : "确定");
        box.setCancelButtonText("取消");
        box.setTextValue(index<0 ? "" : current().name);
        if (auto *line=box.findChild<QLineEdit *>()) line->setMaxLength(64);
        while (box.exec()==QDialog::Accepted) {
            const auto name=box.textValue().trimmed();
            bool exists=false;
            for (int i=0;i<book.workspaces.size();++i)
                if (i!=index && book.workspaces.at(i).name.compare(name,Qt::CaseInsensitive)==0) exists=true;
            if (!name.isEmpty() && name.size()<=64 && !exists) return name;
            box.setLabelText(exists?"名称已存在，请使用其他名称":"请输入 1 至 64 个字符");
        }
        return {};
    }
    bool newWorkspace() {
        if (draft || book.workspaces.size()>=maxWorkspaces) return false;
        const auto name=askName();
        if (name.isEmpty()) return false;
        startEdit(Workspace{name,{}},true);
        return true;
    }
    void renameWorkspace() {
        const auto name=askName(book.active);
        if (name.isEmpty() || name==current().name) return;
        auto next=book;
        next.workspaces[next.active].name=name;
        write(std::move(next));
    }
    void deleteWorkspace() {
        if (QMessageBox::question(page,"删除工作区",
            Qt::convertFromPlainText("删除工作区「"+current().name+"」及其图表？设备连接不受影响。"),
            QMessageBox::Yes|QMessageBox::No,QMessageBox::No)!=QMessageBox::Yes) return;
        auto next=book;
        next.workspaces.removeAt(next.active);
        next.active=std::clamp(next.active,0,std::max(0,int(next.workspaces.size())-1));
        write(std::move(next));
    }
    void removeChart(int index) {
        if (!draft || !inRange(index)) return;
        draft->charts.removeAt(index);
        selected=std::clamp(index,0,std::max(0,int(draft->charts.size())-1));
        inspector->display(-1,nullptr,{});
        draw();
    }
    void add(Source source,int index,QPoint at={-1,-1}) {
        if (!draft) return;
        if (!inspector->valid()) {hint("请先修正图表属性"); return;}
        if (inRange(index)) {
            const auto &chart=draft->charts.at(index);
            const auto error=addError(chart,source);
            if (!error.isEmpty()) {
                if (!chart.sources.isEmpty() && (!compatible(chart.sources.first().kind,source.kind) ||
                        (chart.seconds==600 && !processKind(source.kind)))) {
                    if (QMessageBox::question(page,"无法叠加",error+"\n为这个指标新建图表？",
                            QMessageBox::Yes|QMessageBox::No,QMessageBox::No)!=QMessageBox::Yes) return;
                    index=-1;
                } else {hint(error); return;}
            }
        }
        if (inRange(index)) {
            auto &chart=draft->charts[index];
            source.color=nextColor(chart);
            chart.sources.append(std::move(source));
        } else {
            Chart chart;
            chart.rect=placement(*draft,at);
            if (!chart.rect.isValid()) {hint("画布已满，请先调整或删除图表");return;}
            chart.title=(networkKind(source.kind) ? QString("网卡吞吐量") :
                processKind(source.kind) ? source.object+"  ·  "+metricName(source.kind) :
                metricName(source.kind)).left(64);
            source.color=nextColor(chart);
            chart.sources.append(std::move(source));
            index=draft->charts.size();
            draft->charts.append(std::move(chart));
        }
        selected=index;
        hint();
        draw();
        canvas->reveal(selected);
    }
};

DashboardPage::DashboardPage(QWidget *parent):QWidget(parent),ui_(new Impl(this)) {
    setObjectName("dashboardPage");
    ui_->controls();
}
void DashboardPage::initialize(const Snapshot &snapshot,const QString &file) {
    ui_->file=file;
    ui_->snapshot=snapshot;
    ui_->initialized=true;
    ui_->customized=!file.isEmpty() && dash::load(file,ui_->book,ui_->loadError);
    if (!ui_->customized) ui_->book=defaults(snapshot);
    ui_->controls();
    ui_->draw();
}
void DashboardPage::refresh(const Snapshot &snapshot) {ui_->refresh(snapshot);}
bool DashboardPage::requestLeave() {return ui_->leave();}
QStringList DashboardPage::workspaceNames() const {
    QStringList names;
    for (const auto &ws:std::as_const(ui_->book.workspaces)) names.append(ws.name);
    return names;
}
int DashboardPage::currentWorkspace() const {return ui_->book.active;}
QStringList DashboardPage::references(const QString &id) const {
    QStringList names;
    for (const auto &ws:std::as_const(ui_->book.workspaces))
        for (const auto &c:ws.charts) for (const auto &s:c.sources)
            if (s.device==id && !names.contains(ws.name)) names.append(ws.name);
    return names;
}
bool DashboardPage::activate(int index) {
    auto &book=ui_->book;
    if (index==book.active) return true;
    if (index<0 || index>=book.workspaces.size() || !requestLeave()) return false;
    book.active=index;
    ui_->selected=0;
    ui_->controls();
    ui_->draw();
    if (workspacesChanged) workspacesChanged();
    return true;
}
void DashboardPage::addProcess(int device,const Process &p,int metric) {
    if (device<0 || device>=ui_->snapshot.devices.size() || p.exited || p.uncertain ||
        metric<0 || metric>2) return;
    const auto &d=ui_->snapshot.devices.at(device);
    if (!d.online) return;
    const auto kind=metric==1?Kind::Rss:metric==2?Kind::Threads:Kind::ProcessCpu;
    const auto source=forProcess(d,p,kind);
    if (!ui_->hasWorkspace() && !ui_->newWorkspace()) return;
    const auto &charts=ui_->current().charts;
    QStringList options{"新建图表"};
    QList<int> targets{-1};
    for (int i=0;i<charts.size();++i) {
        const auto &c=charts.at(i);
        if (addError(c,source).isEmpty()) {
            options<<QString("叠加到 %1  ·  %2").arg(i+1).arg(c.title);
            targets<<i;
        } else {
            for (const auto &s:c.sources) if (sameSource(s,source)) {
                ui_->begin();
                ui_->selected=i;
                ui_->draw();
                ui_->canvas->reveal(i);
                ui_->hint("该指标已添加，已定位到现有图表");
                return;
            }
        }
    }
    int index=-1;
    if (options.size()>1) {
        bool ok=false;
        const auto choice=QInputDialog::getItem(this,"添加进程指标",sourceName(source),options,0,false,&ok);
        if (!ok) return;
        index=targets.value(options.indexOf(choice),-1);
    }
    ui_->begin();
    ui_->add(source,index);
}
QSet<ProcessKey> DashboardPage::tracked(int deviceIndex) const {
    QSet<ProcessKey> result;
    if (deviceIndex<0 || deviceIndex>=ui_->snapshot.devices.size()) return result;
    const auto &d=ui_->snapshot.devices.at(deviceIndex);
    const auto id=deviceId(d);
    auto collect=[&](const Workspace &ws) {
        for (const auto &c:ws.charts) for (const auto &s:c.sources) {
            if (s.device!=id || !processKind(s.kind)) continue;
            if (!s.collector) result.insert(s.process);
            else if (d.collectorPid>0) {
                for (const auto &p:d.processes)
                    if (p.pid==d.collectorPid && !p.exited && !p.uncertain) result.insert(p.key());
            }
        }
    };
    for (const auto &ws:std::as_const(ui_->book.workspaces)) collect(ws);
    if (ui_->draft) collect(*ui_->draft);
    return result;
}
QString DashboardPage::cadence() const {
    QSet<int> periods;
    for (const auto &c:ui_->current().charts) for (const auto &s:c.sources) {
        const auto *d=findDevice(ui_->snapshot,s.device);
        if (d && d->online) periods.insert(d->intervalMs);
    }
    return periods.isEmpty()?QString("等待采样"):periods.size()>1?QString("混合周期"):intervalText(*periods.cbegin());
}
} // namespace monitor
