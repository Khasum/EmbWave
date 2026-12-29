#include "frame_panel.h"
#include "frame_compare_panel.h"
#include "frame_timeline.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <algorithm>

namespace monitor {
namespace {
template<class T> T *named(T *w,const QString &name) {w->setObjectName(name);return w;}
QLabel *label(const QString &s={}) {
    auto *l=new QLabel(s);
    l->setTextFormat(Qt::PlainText);
    return l;
}
QString site(const PointTrack &t) {
    return QFileInfo(t.source.path).fileName()+":"+QString::number(t.source.line);
}
QString us(quint64 n) {
    return QString::number(n/1000)+"."+QString::number(n%1000).rightJustified(3,'0');
}
QString identity(const FrameRow &row) {
    return row.qualifier.isEmpty()?row.key:row.key+" / "+row.qualifier;
}
QString statusText(const FrameRow &row) {
    if (row.ambiguous()) return "关联歧义";
    if (row.reversed()) return "顺序异常";
    return row.missing()?"缺测":"完整";
}
// Resolve by field identity, not by column number. Columns can move after
// unchecking and re-checking a variable, even on the very same instruction.
struct Mapping {
    QString tag;
    PointField key;
    std::optional<PointField> qualifier;
};
using Plan=QList<Mapping>;

bool integral(const PointField &f) {return f.kind=="u" || f.kind=="i";}
QString validate(const PointGroup &group,const Plan &plan,QList<FrameLane> &out) {
    out.clear();
    if (plan.isEmpty()) return {};
    const int count=int(std::count_if(group.tracks.begin(),group.tracks.end(),
        [](const auto &it){return it.second.enabled;}));
    if (plan.size()<2 || count!=plan.size()) return "参与采集的点已变化，请重新设置帧关联。";
    const auto &ref=plan.first();
    auto same=[](const PointField &a,const PointField &b) {
        return integral(a) && a.bytes==b.bytes && a.kind==b.kind;
    };
    for (const auto &p:plan) {
        const auto it=group.tracks.find(p.tag);
        if (it==group.tracks.end() || !it->second.enabled) return "请重新确认参与帧关联的采集点。";
        const auto &fields=it->second.chosen;
        const int a=int(fields.indexOf(p.key)),b=p.qualifier?int(fields.indexOf(*p.qualifier)):-1;
        if (a<0 || (p.qualifier && b<0))
            return QString("请在 %1 点 Watch 勾选所需的整数变量，重新配置帧关联。").arg(p.tag);
        if (!same(p.key,ref.key)) return "各点主键须为位宽和符号相同的整数。";
        if (p.qualifier.has_value()!=ref.qualifier.has_value()) return "使用第二个键时，请为每个点选择对应字段。";
        if (p.qualifier && (a==b || !same(*p.qualifier,*ref.qualifier)))
            return "第二个键不能与主键重复，各点的第二个键须为位宽和符号相同的整数。";
        out.append({p.tag,a,b});
    }
    return {};
}

bool editPlan(QWidget *parent,const PointGroup &group,Plan &plan) {
    QDialog dialog(parent);
    dialog.setObjectName("framePlan");
    dialog.setWindowTitle("同帧关联   ·   业务键与阶段顺序");
    auto *box=new QVBoxLayout(&dialog);
    auto *intro=label("按执行顺序排列各点。主键选帧号或业务序号，存在多路数据或回绕时请加选流编号或轮次。\n"
                      "只列出各点 Watch 已勾选的整数。每个组合键应唯一对应一帧，同点重复命中会标记歧义。");
    intro->setWordWrap(true);
    box->addWidget(intro);
    auto *area=new QScrollArea;
    area->setWidgetResizable(true);
    auto *contents=new QWidget;
    auto *grid=new QGridLayout(contents);
    area->setWidget(contents);
    box->addWidget(area,1);
    struct Input {QString tag; QLabel *title; QComboBox *key,*qualifier;};
    QList<Input> inputs;
    QStringList order;
    for (const auto &p:plan) order.append(p.tag);
    for (const auto &[tag,t]:group.tracks) if (t.enabled && !order.contains(tag)) order.append(tag);
    bool sampling=false;
    for (const auto &tag:order) {
        const auto it=group.tracks.find(tag);
        if (it==group.tracks.end() || !it->second.enabled) continue;
        const auto &t=it->second;
        sampling|=t.every>1;
        auto *key=named(new QComboBox,"frameKey_"+tag);
        auto *extra=named(new QComboBox,"frameQualifier_"+tag);
        key->addItem("选择整数变量",-1);
        extra->addItem("无",-1);
        const auto old=std::find_if(plan.cbegin(),plan.cend(),[&](const auto &m){return m.tag==tag;});
        for (int i=0;i<t.chosen.size();++i) {
            const auto &field=t.chosen[i];
            if (!integral(field)) continue;
            for (auto *combo:{key,extra}) {
                combo->addItem(field.name,i);
                combo->setItemData(combo->count()-1,field.type+"  ·  "+field.location,Qt::ToolTipRole);
            }
            if (old==plan.cend()?field.name=="frame_id":field==old->key) key->setCurrentIndex(key->count()-1);
            if (old!=plan.cend() && old->qualifier==field) extra->setCurrentIndex(extra->count()-1);
        }
        auto *title=label(tag+"    "+site(t)+"    ·    "+t.thread);
        title->setToolTip(title->text());
        title->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        inputs.append({tag,title,key,extra});
    }
    auto *warning=label();
    warning->setWordWrap(true);
    box->addWidget(warning);
    auto *buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setText("应用关联");
    buttons->button(QDialogButtonBox::Cancel)->setText("取消");
    auto *disable=named(buttons->addButton("关闭帧关联",QDialogButtonBox::ResetRole),"frameDisable");
    disable->setVisible(!plan.isEmpty());
    box->addWidget(buttons);
    Plan next;
    auto update=[&] {
        next.clear();
        for (const auto &t:inputs) {
            const auto &fields=group.tracks.at(t.tag).chosen;
            const int a=t.key->currentData().toInt(),b=t.qualifier->currentData().toInt();
            if (a<0 || a>=fields.size() || b>=fields.size()) {
                next.clear();break;
            }
            Mapping m{t.tag,fields.at(a),{}};
            if (b>=0) m.qualifier=fields.at(b);
            next.append(m);
        }
        QList<FrameLane> lanes;
        const auto why=next.size()<2?QString("至少启用两个点，并为每个点从 Watch 中选择一个整数主键。"):
            validate(group,next,lanes);
        buttons->button(QDialogButtonBox::Ok)->setEnabled(why.isEmpty());
        warning->setText(!why.isEmpty()?why:sampling?"抽样会过滤命中，各点可能保留不同帧。只计算可确认的区间。":
            "使用设备单调时钟。首点为相对零点，首末两点计算端到端延迟。");
    };
    auto arrange=[&] {
        for (int i=0;i<inputs.size();++i) {
            auto &w=inputs[i];
            grid->addWidget(w.title,i+1,1);
            grid->addWidget(w.key,i+1,2);
            grid->addWidget(w.qualifier,i+1,3);
        }
        update();
    };
    grid->addWidget(label("顺序"),0,0);
    grid->addWidget(label("采集点 / 指令位置 / 线程"),0,1);
    grid->addWidget(label("主键"),0,2);
    grid->addWidget(label("第二个键 · 可选"),0,3);
    grid->setColumnStretch(1,2);
    for (int i=0;i<inputs.size();++i) {
        auto *arrows=new QHBoxLayout;
        for (int n:{-1,1}) {
            auto *move=new QPushButton(n<0?"↑":"↓");
            move->setFixedWidth(32);
            move->setAutoDefault(false);
            move->setEnabled(i+n>=0 && i+n<inputs.size());
            QObject::connect(move,&QPushButton::clicked,&dialog,[&,i,n]{inputs.swapItemsAt(i,i+n);arrange();});
            arrows->addWidget(move);
        }
        grid->addLayout(arrows,i+1,0);
        for (auto *combo:{inputs[i].key,inputs[i].qualifier}) {
            combo->setMinimumWidth(145);
            combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
            QObject::connect(combo,&QComboBox::currentIndexChanged,&dialog,update);
        }
    }
    grid->setRowStretch(int(inputs.size()+1),1);
    arrange();
    QObject::connect(buttons,&QDialogButtonBox::accepted,&dialog,&QDialog::accept);
    QObject::connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
    QObject::connect(disable,&QPushButton::clicked,&dialog,[&]{next.clear();dialog.accept();});
    dialog.resize(850,220+std::min(9,int(inputs.size()))*41);
    if (dialog.exec()!=QDialog::Accepted) return false;
    plan=next;
    return true;
}
} // namespace

struct FramePanel::Impl {
    FramePanel *host;
    const PointGroup &group;
    const FrameHistory &history;
    Plan draft;
    QStringList tags;
    QList<quint64> ids;
    quint64 held=0,visible=0,explicitOrdinal=0,lastLinked=0;
    int lane=0;
    bool linked=false;
    bool pending=false;
    quint64 candidateFrame=0;
    int candidateLane=-1;
    QElapsedTimer clock;
    FrameTimeline *chart=new FrameTimeline;
    QTreeWidget *list=named(new QTreeWidget,"frameList");
    QTreeWidget *stages=named(new QTreeWidget,"frameStages");
    QPushButton *prev=named(new QPushButton("‹ 上一帧"),"framePrev");
    QPushButton *next=named(new QPushButton("下一帧 ›"),"frameNext");
    QPushButton *follow=named(new QPushButton("跟随最新"),"frameFollow");
    QPushButton *timelineMode=named(new QPushButton("连续时间线"),"frameTimelineMode");
    QPushButton *trackMode=named(new QPushButton("线程轨道"),"frameTrackMode");
    QPushButton *compare=named(new QPushButton("双帧对比…"),"frameCompare");
    QCheckBox *abnormal=named(new QCheckBox("仅异常帧"),"frameAbnormal");
    QLineEdit *filter=named(new QLineEdit,"frameFind");
    QLabel *title=label();
    QLabel *total=named(label(),"frameTotal");
    QLabel *quality=named(label(),"frameQuality");
    QLabel *keys=label();
    QComboBox *candidates=named(new QComboBox,"frameCandidates");

    Impl(FramePanel *panel,const PointGroup &g):host(panel),group(g),history(group.frames) {
        auto *all=new QVBoxLayout(host);
        all->setContentsMargins(6,5,6,6);
        all->setSpacing(5);
        auto *bar=new QHBoxLayout;
        filter->setClearButtonEnabled(true);
        filter->setPlaceholderText("查找业务键");
        filter->setMaximumWidth(186);
        filter->setMinimumWidth(96);
        bar->addWidget(filter);
        bar->addWidget(abnormal);
        bar->addSpacing(8);
        bar->addWidget(prev);
        bar->addWidget(next);
        bar->addWidget(follow);
        timelineMode->setCheckable(true);
        timelineMode->setToolTip("在单帧阶段图与多帧连续时间线之间切换");
        bar->addWidget(timelineMode);
        trackMode->setCheckable(true);
        trackMode->setEnabled(false);
        trackMode->setToolTip("按采集点所在的线程绘制 Perfetto 风格轨道");
        bar->addWidget(trackMode);
        compare->setToolTip("选择两帧、共同零点并查看阶段和变量差值");
        bar->addWidget(compare);
        title->setStyleSheet("font-size:15px;font-weight:600;color:palette(link)");
        title->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        bar->addWidget(title,1);
        candidates->setVisible(false);
        candidates->setMaximumWidth(270);
        bar->addWidget(candidates);
        total->setStyleSheet("font-size:17px;font-weight:600;");
        bar->addWidget(total);
        all->addLayout(bar);

        auto *split=new QSplitter(Qt::Horizontal);
        split->setChildrenCollapsible(false);
        list->setHeaderLabels({"帧号","状态","端到端 / μs"});
        stages->setHeaderLabels({"点","源码位置","线程 / TID","相对首点 / μs","阶段耗时 / μs","事件"});
        for (auto *tree:{list,stages}) {
            tree->setRootIsDecorated(false);
            tree->setAlternatingRowColors(true);
            tree->setUniformRowHeights(true);
            tree->setSelectionMode(QAbstractItemView::SingleSelection);
            tree->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
            tree->header()->setStretchLastSection(false);
            tree->header()->setMinimumSectionSize(44);
            tree->setStyleSheet("QTreeView::item{min-height:23px;}");
            tree->setMinimumHeight(78);
        }
        list->setColumnWidth(1,88);
        list->setColumnWidth(2,107);
        list->header()->setSectionResizeMode(0,QHeaderView::Stretch);
        list->setMinimumWidth(252);
        stages->setColumnWidth(0,48);
        stages->setColumnWidth(5,102);
        stages->headerItem()->setTextAlignment(5,Qt::AlignCenter);
        for (int i:{1,2}) stages->header()->setSectionResizeMode(i,QHeaderView::Stretch);
        for (int i:{3,4}) stages->setColumnWidth(i,142);
        stages->setMinimumWidth(320);
        auto *right=new QSplitter(Qt::Vertical);
        right->setChildrenCollapsible(false);
        right->addWidget(chart);
        right->addWidget(stages);
        right->setSizes({275,157});
        split->addWidget(list);
        split->addWidget(right);
        split->setSizes({338,1110});
        split->setStretchFactor(1,1);
        all->addWidget(split,1);
        auto *line=new QHBoxLayout;
        quality->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        keys->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        keys->setAlignment(Qt::AlignRight|Qt::AlignVCenter);
        line->addWidget(quality,3);
        line->addWidget(keys,2);
        all->addLayout(line);
        QObject::connect(prev,&QPushButton::clicked,host,[this]{step(1);});
        QObject::connect(next,&QPushButton::clicked,host,[this]{step(-1);});
        QObject::connect(follow,&QPushButton::clicked,host,[this]{resume();});
        QObject::connect(filter,&QLineEdit::textChanged,host,[this]{resume();});
        QObject::connect(abnormal,&QCheckBox::toggled,host,[this]{resume();});
        QObject::connect(list,&QTreeWidget::itemClicked,host,[this](auto *item){
            pin(item->data(0,Qt::UserRole).toULongLong(),lane);
        });
        QObject::connect(stages,&QTreeWidget::itemClicked,host,[this](auto *item){
            pin(visible,stages->indexOfTopLevelItem(item));
        });
        QObject::connect(candidates,&QComboBox::activated,host,[this](int i){
            pin(visible,lane,candidates->itemData(i).toULongLong());
        });
        chart->picked=[this](int index){pin(visible,index);};
        chart->framePicked=[this](quint64 id,int index){pin(id,index);};
        QObject::connect(timelineMode,&QPushButton::toggled,host,[this](bool on){
            timelineMode->setText(on?"单帧阶段图":"连续时间线");
            trackMode->setEnabled(!on);
            if (on && trackMode->isChecked()) {
                const QSignalBlocker guard(trackMode);
                trackMode->setChecked(false);
            }
            chart->setTrackMode(!on && trackMode->isChecked());
            render();
        });
        QObject::connect(trackMode,&QPushButton::toggled,host,[this](bool on){
            chart->setTrackMode(!timelineMode->isChecked() && on);
            render();
        });
        QObject::connect(compare,&QPushButton::clicked,host,[this] {
            const auto rows=history.window();
            if (rows.size()<2) return;
            const quint64 first=held?held:visible;
            quint64 second=0;
            const int at=ids.indexOf(first);
            if (at>=0 && at+1<ids.size()) second=ids.at(at+1);
            if (!second) for (const auto &row:rows) if (row.id!=first) {second=row.id;break;}
            FrameCompareDialog dialog(host,group,rows,tags,first,second);
            dialog.locate=[this](quint64 id,int lane){pin(id,lane);};
            dialog.comparisonChanged=[this](quint64 baseId,quint64 otherId,int) {
                chart->setComparison(baseId,otherId);
            };
            dialog.syncComparison();
            dialog.exec();
            chart->setComparison(0,0);
        });
    }

    void resume() {
        held=explicitOrdinal=0;
        if (linked && host->resumed) host->resumed();
        linked=false;
        render();
    }
    void step(int delta) {
        const int idx=int(ids.indexOf(visible));
        if (idx>=0 && idx+delta>=0 && idx+delta<ids.size()) pin(ids.at(idx+delta),lane);
    }
    void pin(quint64 id,int index,quint64 ordinal=0) {
        if (!id || !history.find(id) || index<0 || index>=tags.size()) return;
        held=id;
        lane=index;
        explicitOrdinal=ordinal;
        linked=false;
        render();
    }
    void newRun() {
        tags.clear();
        candidates->clear();
        candidateFrame=0;
        candidateLane=-1;
        QStringList names;
        for (const auto &l:history.lanes()) {
            tags.append(l.tag);
            const auto &fields=group.tracks.at(l.tag).capture;
            auto name=fields.at(l.key).name;
            if (l.qualifier>=0) name+=" / "+fields.at(l.qualifier).name;
            names.append(name);
        }
        names.removeDuplicates();
        keys->setText(tags.isEmpty()?QString():tags.join(" → ")+"    ·    "+names.join("，")+"    ·    CLOCK_MONOTONIC");
        keys->setToolTip(Qt::convertFromPlainText(keys->text()));
        list->headerItem()->setText(0,!history.lanes().isEmpty() && history.lanes().first().qualifier>=0?
                                     "帧号 / 第二键":"帧号");
        stages->headerItem()->setText(3,tags.isEmpty()?"相对首点 / μs":"相对 "+tags.first()+" / μs");
        const QSignalBlocker guard(filter),lock(abnormal);
        filter->clear();
        abnormal->setChecked(false);
        lane=0;
        held=explicitOrdinal=0;
        linked=false;
        render();
    }

    void render() {
        pending=false;
        clock.restart();
        int complete=0,missing=0,ambiguous=0,reversed=0,endpoints=0;
        quint64 filtered=0,lost=0;
        const auto all=history.recent();
        ids.clear();
        const auto search=filter->text().trimmed();
        for (auto id:all) {
            const auto &row=*history.find(id);
            const bool good=row.complete();
            complete+=good;
            missing+=row.missing();
            ambiguous+=row.ambiguous();
            reversed+=row.reversed();
            endpoints+=row.duration(0,int(tags.size())-1).has_value();
            if ((!abnormal->isChecked() || !good) &&
                (search.isEmpty() || identity(row).contains(search))) ids.append(id);
        }
        for (const auto &tag:tags) {
            const auto &log=group.tracks.at(tag).history;
            filtered+=log.filtered();
            lost+=log.missing();
        }
        const auto summary=QString("完整 %1 / %2    ·    首末有效 %3    ·    缺测 %4    歧义 %5    逆序 %6    ·    无效键 %7    过滤 %8    缺失 %9")
            .arg(complete).arg(all.size()).arg(endpoints).arg(missing).arg(ambiguous).arg(reversed)
            .arg(history.invalid()).arg(filtered).arg(lost);
        quality->setText(summary);
        quality->setToolTip(summary+QString("\n前六项统计当前保留帧，异常类型可重叠。无效键、过滤和缺失按本轮事件计数。\n"
            "采集中缺测可能随数据到达而修正。已滚出 %1 帧，当前筛选共 %2 帧。").arg(history.evicted()).arg(ids.size()));
        visible=held?held:ids.value(0);
        // Show the newest completed path in live mode while batches arrive
        // independently. Do not get stuck there if a point stops producing.
        if (!held && group.running()) for (auto id:ids.mid(0,6)) {
            if (history.find(id)->complete()) {visible=id;break;}
        }
        const int index=int(ids.indexOf(visible));
        const auto *row=history.find(visible);
        prev->setEnabled(index>=0 && index+1<ids.size());
        next->setEnabled(index>0);
        follow->setEnabled(held!=0);
        populateList(index);
        total->setProperty("ns",QVariant{});
        total->clear();
        if (timelineMode->isChecked()) {
            QStringList labels;
            for (const auto &tag:tags) {
                const auto &track=group.tracks.at(tag);
                auto text=tag;
                const auto thread=track.recordedThread.isEmpty()?track.thread:track.recordedThread;
                const auto tid=track.recordedTid>0?track.recordedTid:track.tid;
                if (!thread.isEmpty()) text+="   ·   "+thread;
                if (tid>0) text+=" / TID "+QString::number(tid);
                labels.append(text);
            }
            chart->setTrackLabels(labels);
            chart->setTrackMode(!timelineMode->isChecked() && trackMode->isChecked());
            chart->setFrames(tags,history.window(),held?held:visible,held?lane:-1);
        } else {
            chart->setFrame(tags,row,held?lane:-1);
        }
        stages->setVisible(row);
        if (!row) {
            candidates->hide();
            stages->clear();
            title->setText(held?"该帧已滚出历史，请重新选择":ids.isEmpty() && !all.isEmpty()?"没有匹配的帧":
                history.invalid()?"没有有效的业务键":"等待命中");
            if (held && linked && host->resumed) host->resumed();
            linked=false;
            return;
        }
        const auto last=int(tags.size())-1;
        const auto elapsed=row->duration(0,last);
        if (elapsed) total->setProperty("ns",QVariant::fromValue(*elapsed));
        total->setText(QString("%1 → %2     %3").arg(tags.first(),tags.last(),elapsed?us(*elapsed)+" μs":"—"));
        total->setToolTip("端到端延迟取首末点的设备时间差，允许中间点缺测。");
        const auto mode=held?"历史":group.running()?"实时":"已停止";
        title->setText(QString("%1   ·   帧 %2   ·   %3   ·   %4").arg(mode,identity(*row),
            held?tags[lane]:statusText(*row),held?statusText(*row):"点选阶段联动 Watch"));
        title->setToolTip(title->text()+(row->reordered?"\n跨点批次到达顺序与命中时间不同，已按设备时间核对。":""));
        details(*row);
    }
    void populateList(int index) {
        const QSignalBlocker guard(list);
        // Bound widget churn independently from the time/key index. Search
        // and previous/next traverse the full history, not just this page.
        constexpr int page=160;
        const int size=int(ids.size()),start=std::clamp(index-page/2,0,std::max(0,size-page));
        const int n=std::min(size,page);
        while (list->topLevelItemCount()>n) delete list->takeTopLevelItem(n);
        for (int i=0;i<n;++i) {
            auto *item=list->topLevelItem(i);
            if (!item) item=new QTreeWidgetItem(list);
            const auto &row=*history.find(ids.at(start+i));
            item->setData(0,Qt::UserRole,row.id);
            item->setText(0,identity(row));
            item->setToolTip(0,item->text(0));
            item->setText(1,statusText(row));
            item->setForeground(1,row.complete()?QBrush():QBrush(QColor("#e48c42")));
            const auto ns=row.duration(0,int(tags.size())-1);
            item->setText(2,ns?us(*ns):"—");
            item->setTextAlignment(2,Qt::AlignRight|Qt::AlignVCenter);
        }
        auto *item=index<0?nullptr:list->topLevelItem(index-start);
        if (item!=list->currentItem()) list->setCurrentItem(item);
        if (item && held && !linked) list->scrollToItem(item);
        else if (!held && list->currentItem()) list->scrollToTop();
    }
    void details(const FrameRow &row) {
        const QSignalBlocker guard(stages);
        const auto &options=row.hits[lane];
        quint64 ordinal=0;
        candidates->setVisible(held && options.size()>1);
        if (options.size()==1) ordinal=options.first().ordinal;
        else if (held && options.size()>1) {
            if (!candidates->view()->isVisible()) {
                if (candidateFrame!=row.id || candidateLane!=lane ||
                    candidates->itemData(1).toULongLong()!=options.first().ordinal) {
                    candidateFrame=row.id;
                    candidateLane=lane;
                    candidates->clear();
                    candidates->addItem("",0);
                }
                candidates->setItemText(0,QString("%1 次命中 · 选择候选").arg(options.size()));
                for (int i=candidates->count()-1;i<options.size();++i) {
                    const auto hit=options.at(i);
                    candidates->addItem(QString("#%1    %2 ns").arg(hit.ordinal).arg(hit.ns),hit.ordinal);
                }
                candidates->setCurrentIndex(std::max(0,candidates->findData(explicitOrdinal)));
            }
            if (explicitOrdinal && history.locate(tags[lane],explicitOrdinal)==row.id) ordinal=explicitOrdinal;
        }
        while (stages->topLevelItemCount()>tags.size()) delete stages->takeTopLevelItem(int(tags.size()));
        for (int i=0;i<tags.size();++i) {
            auto *item=stages->topLevelItem(i);
            if (!item) item=new QTreeWidgetItem(stages);
            const auto &t=group.tracks.at(tags[i]);
            const auto &v=row.hits[i];
            item->setText(0,tags[i]);
            item->setText(1,site(t));
            item->setToolTip(1,Qt::convertFromPlainText(t.source.path+"\n"+t.source.instruction));
            item->setText(2,t.recordedThread);
            item->setData(0,Qt::UserRole,v.size()==1?QVariant::fromValue(v.first().ns):QVariant{});
            item->setToolTip(0,v.size()==1?QString("%1 ns").arg(v.first().ns):QString());
            for (int col:{3,4}) {
                const int from=col==3?0:i-1;
                const auto ns=row.duration(from,i);
                const bool reverse=from>=0 && v.size()==1 && row.hits[from].size()==1 && !ns;
                item->setData(col,Qt::UserRole,ns?QVariant::fromValue(*ns):QVariant{});
                item->setText(col,ns?us(*ns):reverse?"顺序异常":"—");
                item->setTextAlignment(col,Qt::AlignRight|Qt::AlignVCenter);
                item->setToolTip(col,from>=0?tags[from]+" → "+tags[i]+(ns?"   ·   "+QString::number(*ns)+" ns":""):"");
            }
            item->setText(5,v.isEmpty()?"缺测":v.size()==1?"#"+QString::number(v.first().ordinal):
                i==lane && ordinal?QString("#%1 · 歧义").arg(ordinal):QString("%1 个候选").arg(v.size()));
            item->setTextAlignment(5,Qt::AlignCenter);
        }
        auto *active=held?stages->topLevelItem(lane):nullptr;
        if (stages->currentItem()!=active) stages->setCurrentItem(active);
        if (held && (!linked || lastLinked!=ordinal)) {
            linked=true;
            lastLinked=ordinal;
            if (host->selected) host->selected(tags[lane],ordinal);
        }
    }
};

FramePanel::FramePanel(const PointGroup &group):d(std::make_unique<Impl>(this,group)) {}
FramePanel::~FramePanel()=default;
bool FramePanel::configure() {return editPlan(this,d->group,d->draft);}
bool FramePanel::configured() const {return !d->draft.isEmpty();}
QByteArray FramePanel::configuration(const QString &build) const {
    QJsonArray lanes;
    for (const auto &mapping:d->draft) {
        lanes.append(QJsonObject{{"tag",mapping.tag},
                                 {"keyId",mapping.key.id},
                                 {"qualifierId",mapping.qualifier?mapping.qualifier->id:-1}});
    }
    QJsonObject object{{"type","frame-config"},{"version",1},{"lanes",lanes}};
    if (!build.isEmpty()) object.insert("buildId",build);
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}
QString FramePanel::resolve(QList<FrameLane> &lanes) const {return validate(d->group,d->draft,lanes);}
QString FramePanel::description() const {
    QStringList parts;
    bool sampled=false;
    for (const auto &m:d->draft) {
        parts.append(m.tag+" ("+m.key.name+(m.qualifier?", "+m.qualifier->name:"")+")");
        sampled|=d->group.tracks.at(m.tag).every>1;
    }
    return parts.isEmpty()?QString():QString("帧关联    ")+parts.join(" → ")+
        (sampled?"\n抽样可能在不同点保留不同帧，缺少端点的区间会留空。":"");
}
void FramePanel::reset() {d->draft.clear();d->newRun();}
void FramePanel::started() {d->newRun();}
void FramePanel::refresh(bool force,bool changed) {
    if (d->tags.isEmpty()) return;
    d->pending|=changed;
    if (force || (d->pending && isVisible() && d->clock.elapsed()>=125)) d->render();
}
void FramePanel::revisit() {
    // Relink an available hit after visiting another view. If it expired
    // while hidden, render() still needs the link to release the frozen Watch.
    if (d->history.find(d->held)) d->linked=false;
    refresh(true);
}
bool FramePanel::locate(const QString &tag,quint64 ordinal) {
    const auto id=d->history.locate(tag,ordinal);
    if (!id) return false;
    const QSignalBlocker guard(d->filter),lock(d->abnormal);
    d->filter->clear();
    d->abnormal->setChecked(false);
    d->pin(id,int(d->tags.indexOf(tag)),ordinal);
    return true;
}
} // namespace monitor
