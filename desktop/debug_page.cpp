#include "debug_page.h"
#include "debug_recovery.h"
#include "fast_history.h"
#include "point_panel.h"
#include "resource_track_panel.h"
#include "source_view.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCompleter>
#include <QDockWidget>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QFile>
#include <QTextDocument>
#include <QFileInfo>
#include <QHeaderView>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMainWindow>
#include <QMenu>
#include <QMessageBox>
#include <QMutexLocker>
#include <QPointer>
#include <QPushButton>
#include <QScreen>
#include <QSettings>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QTabWidget>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <atomic>
#include <optional>
#include <utility>

namespace monitor {
namespace {
QLabel *plain(const QString &s, const char *id="muted") {
    auto *label=new QLabel(s);
    label->setTextFormat(Qt::PlainText);
    label->setObjectName(id);
    return label;
}

template<class T> T *named(T *w,const char *id) { w->setObjectName(id);return w; }

struct Connection {
    explicit Connection(SshConfig config):ssh(std::move(config)) {}
    ~Connection() {ssh.password.fill(0);}
    SshConfig ssh;
    std::atomic_bool retired{false};
};

// SSH produces complete framed messages. Nothing in this queue touches Qt
// widgets. On overload fail the subscription instead of losing raw records.
struct Feed {
    QMutex lock;
    QList<QByteArray> incoming;
    qsizetype bytes=0;
    QString result;
    QByteArray command;
    bool enqueue(QByteArray data) {
        QMutexLocker guard(&lock);
        if (incoming.size()>=512 || bytes+data.size()>12*1024*1024) {
            result="高速通道积压超限，请降低频率或减少通道";
            return false;
        }
        bytes+=data.size();
        incoming.append(std::move(data));
        return true;
    }
    void run(const std::shared_ptr<Connection> &connection,QByteArray file,QString id) {
        auto error=[this](const QString &message) {
            QMutexLocker guard(&lock);
            if (result.isEmpty()) result=message;
        };
        auto &cfg=connection->ssh;
        if (!file.isEmpty()) {
            const auto r=cacheSymbols(cfg,id,file);
            if (!r.error.isEmpty()) return error(r.error);
        }
        SshCallbacks cb;
        cb.cancelled=[] {return QThread::currentThread()->isInterruptionRequested();};
        cb.pathUpdate=[this] {QMutexLocker guard(&lock);return std::exchange(command,{});};
        cb.frame=[this](QByteArray data,QString){return enqueue(std::move(data));};
        auto check=cfg;
        check.watchInfo=true;
        auto info=runSsh(check,cb);
        if (info.code!=SshResult::Stopped || cb.cancelled()) return error(info.message);
        // A negative direct access check can still be followed by an explicitly
        // authorized --watch-run session. Only its actual handshake is final.
        auto status=runSsh(cfg,cb);
        error(status.message.isEmpty() ? "观察通道已结束" : status.message);
    }
};
}

struct DebugPage::Impl : QObject {
    DebugPage *page;
    QPointer<Session> device,owner;
    QPointer<Session> recoveryDevice;
    QString connectionId,buildId,diagnostics,identity;
    ProcessKey key;
    ProcessKey recoveryKey;
    QString recoveryIdentity,recoveryBuildId;
    DebugRecoveryIdentity expectedRecovery;
    QThread *worker=nullptr;
    QTimer refresh;
    QElapsedTimer timingAge;
    FastHistory::Timing timing;
    std::shared_ptr<Feed> feed;
    std::shared_ptr<Connection> connection;
    FastHistory live;
    std::optional<FastHistory> frozen;
    quint32 revision=0;
    bool ended=true,dirty=false,single=false;
    bool recoveryPending=false,recoveryLaunching=false;
    int cursor=0;
    qint64 markers[2]{-1,-1};

    QSettings settings{QSettings::IniFormat,QSettings::UserScope,"EmbWave","debug"};
    QMainWindow *dockArea=new QMainWindow;
    SourceView *source=new SourceView;
    QTabWidget *side=named(new QTabWidget,"debugSideTabs");
    QTabWidget *lower=named(new QTabWidget,"debugDataTabs");
    ResourceTrackPanel *resources=named(new ResourceTrackPanel,"debugResourceTracks");
    std::unique_ptr<PointPanel> point;
    QComboBox *targets=named(new QComboBox,"debugTarget");
    QPushButton *open=named(new QPushButton("连接进程"),"debugOpen");
    QPushButton *stop=named(new QPushButton("停止采集"),"debugStop");
    QPushButton *load=named(new QPushButton("导入符号"),"debugSymbols");
    QPushButton *diag=named(new QPushButton("能力诊断"),"debugInfo");
    QPushButton *pause=named(new QPushButton("暂停显示"),"debugPause");
    QPushButton *apply=named(new QPushButton("开始采集"),"debugApply");
    QComboBox *rate=named(new QComboBox,"debugRate");
    QComboBox *span=named(new QComboBox,"debugSpan");
    QSpinBox *count=named(new QSpinBox,"debugCount");
    QSpinBox *cpu=named(new QSpinBox,"debugCpu");
    QTreeWidget *vars=named(new QTreeWidget,"debugVars");
    QList<QTreeWidgetItem*> selected;
    QLineEdit *search=named(new QLineEdit,"debugFilter");
    QCheckBox *only=new QCheckBox("已选");
    WatchChart *chart=new WatchChart;
    QSlider *scroll=named(new QSlider(Qt::Horizontal),"debugScroll");
    QLabel *hint=plain("选择目标进程以开始","debugStatus");
    QLabel *summary=plain({},"debugSummary"), *legend=plain({},"debugLegend");
    QLabel *measure=plain("左键 A · 右键 B","debugMeasurement");
    QLabel *budget=plain({},"debugBudget");
    QLabel *target=plain("尚未连接","debugIdentity");
    QList<QDockWidget*> panels;
    QByteArray defaults;
    QString layoutKey;
    QByteArray lastInfoConfig,lastCatalogConfig,lastFastConfig;

    explicit Impl(DebugPage *p) :page(p) {
        auto *outer=new QVBoxLayout(p);
        outer->setContentsMargins(0,0,0,0);
        outer->setSpacing(5);
        auto *toolbar=new QHBoxLayout;
        outer->addLayout(toolbar);
        targets->setEditable(true);
        targets->setInsertPolicy(QComboBox::NoInsert);
        targets->setMinimumContentsLength(12);
        targets->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        targets->completer()->setFilterMode(Qt::MatchContains);
        targets->lineEdit()->setPlaceholderText("搜索进程名或 PID");
        toolbar->addWidget(targets,1);
        toolbar->addWidget(open);
        toolbar->addWidget(stop);
        toolbar->addWidget(load);
        toolbar->addWidget(diag);
        auto *views=named(new QPushButton("面板"),"debugPanels");
        auto *menu=new QMenu(views);
        views->setMenu(menu);
        toolbar->addWidget(views);
        auto *save=named(new QPushButton("保存布局"),"debugSave");
        toolbar->addWidget(save);
        outer->addWidget(dockArea,1);
        dockArea->setWindowFlags(Qt::Widget);
        dockArea->setDockNestingEnabled(true);
        dockArea->setAnimated(false);
        dockArea->setStyleSheet("QDockWidget::title{background:palette(button);padding:4px 7px;font-weight:600;}"
                                "QMainWindow::separator{width:5px;height:5px;background:palette(window);}"
                                "QMainWindow::separator:hover{background:palette(link);}");
        auto addDock=[&](const char *name,const QString &title,QWidget *content,Qt::DockWidgetArea area) {
            auto *dock=named(new QDockWidget(title,dockArea),name);
            dock->setWidget(content);
            dockArea->addDockWidget(area,dock);
            menu->addAction(dock->toggleViewAction());
            panels.append(dock);
        };
        addDock("debugSourceDock","源码   /   指令映射",source,Qt::LeftDockWidgetArea);
        side->addTab(watchPane(),"Watch · 周期采样");
        lower->addTab(scopePane(),"示波器");
        lower->addTab(resources,"系统资源");
        point=std::make_unique<PointPanel>(source,side,lower);
        point->configure=[this](SshConfig &cfg) {
            return owner && owner->device().sessionId==connectionId && owner->debugConfig(key,cfg);
        };
        point->stateChanged=[this]{controls();};
        point->rawEvent=[this](const QByteArray &payload,quint64 deviceNs) {
            if (page->rawPointEvent) page->rawPointEvent(owner,payload,deviceNs);
        };
        point->conditionalStart=[this](const ConditionalPointRule &rule,QString &error) {
            return page->conditionalStart && page->conditionalStart(owner,rule,error);
        };
        point->conditionalDeviceStart=[this](const ConditionalPointRule &rule,QString &error) {
            return page->conditionalDeviceStart && page->conditionalDeviceStart(owner,rule,error);
        };
        point->conditionalDeviceArmed=[this](const ConditionalPointRule &rule,QString &error) {
            return page->conditionalDeviceArmed && page->conditionalDeviceArmed(owner,rule,error);
        };
        point->conditionalIngest=[this](const QByteArray &payload,QString &error) {
            return page->conditionalIngest && page->conditionalIngest(owner,payload,error);
        };
        point->conditionalStop=[this](const QString &reason,QString &error) {
            return page->conditionalStop && page->conditionalStop(owner,reason,error);
        };
        point->conditionalDeviceStop=[this](const QString &reason,QString &error) {
            return page->conditionalDeviceStop && page->conditionalDeviceStop(owner,reason,error);
        };
        point->conditionalSegment=[this](const QByteArray &payload,quint64 deviceNs,QString &error) {
            return page->conditionalSegment && page->conditionalSegment(owner,payload,deviceNs,error);
        };
        point->conditionalRecoveredSegment=[this](const QByteArray &payload,quint64 deviceNs,QString &error) {
            return page->conditionalRecoveredSegment &&
                page->conditionalRecoveredSegment(owner,payload,deviceNs,error);
        };
        point->rawConfig=[this](const QByteArray &payload) {
            if (page->rawConfig) page->rawConfig(owner,payload);
        };
        addDock("debugWatchDock","采集配置",side,Qt::RightDockWidgetArea);
        addDock("debugScopeDock","数据视图",lower,Qt::BottomDockWidgetArea);
        dockArea->resizeDocks({panels[0],panels[1]},{740,387},Qt::Horizontal);
        dockArea->resizeDocks({panels[0],panels[2]},{405,305},Qt::Vertical);
        defaults=dockArea->saveState(1);
        menu->addSeparator();
        menu->addAction("恢复默认布局",this,[this]{restore(defaults);});
        menu->addAction("只看波形",this,[this]{
            restore(defaults); panels[0]->hide();panels[1]->hide();panels[2]->show();
        });
        connect(save,&QPushButton::clicked,this,[this,save]{
            settings.setValue(layoutKey,dockArea->saveState(1));
            settings.sync();
            save->setText(settings.status()==QSettings::NoError?"已保存":"保存失败");
            QTimer::singleShot(1500,save,[save]{save->setText("保存布局");});
        });
        auto *status=new QHBoxLayout;
        target->setMaximumWidth(270);
        measure->setMinimumWidth(182);
        measure->setAlignment(Qt::AlignRight|Qt::AlignVCenter);
        target->setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Preferred);
        hint->setWordWrap(true);
        hint->setTextInteractionFlags(Qt::TextSelectableByMouse);
        status->addWidget(target);
        status->addWidget(hint,1);
        auto *pointHint=plain("命中快照与周期 Watch 独立授权。点事件行或波形暂停显示，左键定位 A，右键定位 B。","pointHint");
        pointHint->setWordWrap(true);
        pointHint->hide();
        status->addWidget(pointHint,1);
        connect(side,&QTabWidget::currentChanged,this,[this,pointHint](int index){
            hint->setVisible(index!=1);
            pointHint->setVisible(index==1);
        });
        outer->addLayout(status);
        connect(open,&QPushButton::clicked,this,[this]{
            const int i=targets->findText(targets->currentText());
            if (!device || i<0) {hint->setText("请从列表选择在线进程");return;}
            const auto id=targets->itemData(i).toString();
            for (const auto &p:device->device().processes)
                if (id==processId(p)) {page->open(device,p);return;}
            hint->setText("所选进程已退出，请刷新");
        });
        connect(load,&QPushButton::clicked,this,[this]{importSymbols();});
        connect(stop,&QPushButton::clicked,this,[this]{
            point->stop();
            if (!ended) finish("周期采集已停止，保留末次采样");
        });
        connect(diag,&QPushButton::clicked,this,[this]{
            QMessageBox box(QMessageBox::Information,"目标与采集能力",{},QMessageBox::Ok,page);
            box.setTextFormat(Qt::PlainText);
            box.setText(identity+"\n"+diagnostics+"\n"+hint->text());
            box.exec();
        });
        connect(&refresh,&QTimer::timeout,this,[this]{drain();});
        refresh.start(33);
        controls();
    }

    static QString processId(const Process &p) {
        return p.bootId+"/"+QString::number(p.pid)+"/"+QString::number(p.started);
    }

    void restore(const QByteArray &bytes) {
        if (bytes.isEmpty() || bytes.size()>65536 || !dockArea->restoreState(bytes,1))
            dockArea->restoreState(defaults,1);
        for (auto *dock:panels) {
            if (!dock->isFloating()) continue;
            const auto at=dock->geometry().center();
            auto *screen=QApplication::screenAt(at);
            if (!screen || !screen->availableGeometry().intersects(dock->frameGeometry()))
                dock->setFloating(false);
        }
    }

    void setDevice(Session *s,bool force=false) {
        if (point && point->busy()) return;
        if (recoveryPending && s!=recoveryDevice) {
            recoveryPending=false;
            recoveryDevice=nullptr;
            recoveryKey={};
            recoveryIdentity.clear();
            recoveryBuildId.clear();
            expectedRecovery={};
            hint->setText("设备目标已切换，已取消旧调试会话的自动恢复。");
        }
        const auto layout=s?QString("layout/live"):QString("layout/demo");
        if (layoutKey!=layout) {
            layoutKey=layout;
            if (!qApp->property("testMode").toBool()) restore(settings.value(layoutKey,defaults).toByteArray());
        }
        force=force || device!=s;
        device=s;
        resources->refresh(s?s->device():Device{});
        open->setEnabled(s && s->device().online);
        if (!s) {
            targets->clear();
            hint->setText("请先连接 Linux 设备，从进程页选择调试目标。");
            return;
        }
        if (!force && (targets->view()->isVisible() || (targets->count() && targets->lineEdit()->hasFocus()))) return;
        const auto previous=targets->currentData().toString();
        const QSignalBlocker guard(targets);
        targets->clear();
        for (const auto &p:s->device().processes) {
            if (!p.exited && !p.uncertain)
                targets->addItem(QString("%1   ·   %2").arg(p.pid).arg(p.name),processId(p));
        }
        targets->setCurrentIndex(targets->findData(previous));
    }

    void attemptRecovery() {
        if (!recoveryPending || recoveryLaunching || owner || connection ||
            !recoveryDevice || !recoveryDevice->device().online || point->busy()) return;
        if (device!=recoveryDevice) return;
        SshConfig config;
        if (!recoveryDevice->debugConfig(recoveryKey,config)) {
            recoveryPending=false;
            recoveryDevice=nullptr;
            expectedRecovery={};
            hint->setText("设备已恢复，但目标进程身份已变化，未自动重建调试通道。请重新选择进程。");
            return;
        }
        if (recoveryBuildId.isEmpty()) {
            recoveryPending=false;
            recoveryDevice=nullptr;
            expectedRecovery={};
            hint->setText("设备已恢复，但旧调试通道没有可核对的 Build ID，未自动重建。请重新选择进程。");
            return;
        }
        recoveryLaunching=true;
        const auto session=recoveryDevice;
        const auto process=recoveryKey;
        const auto name=recoveryIdentity;
        recoveryPending=false;
        recoveryDevice=nullptr;
        expectedRecovery={process,recoveryBuildId};
        start(session,process,name);
        if (owner==session && !ended) point->scheduleConditionSpoolDiscover();
        recoveryLaunching=false;
        hint->setText("设备连接已恢复，正在重建调试通道。采集点和 Watch 订阅需要重新确认，历史条件段会在点通道准备后自动发现。");
    }
    QWidget *watchPane() {
        auto *pane=new QWidget;
        auto *v=new QVBoxLayout(pane);
        v->setContentsMargins(4,4,4,2);
        auto *bar=new QHBoxLayout;
        search->setPlaceholderText("搜索变量名或类型");
        search->setClearButtonEnabled(true);
        bar->addWidget(search,1);
        bar->addWidget(only);
        v->addLayout(bar);
        vars->setRootIsDecorated(false);
        vars->setUniformRowHeights(true);
        vars->setHeaderLabels({"变量","类型","当前值"});
        vars->setColumnWidth(0,178);
        vars->setColumnWidth(1,122);
        vars->setMinimumWidth(255);
        vars->header()->setMinimumSectionSize(45);
        vars->setStyleSheet("QTreeView::item{min-height:23px;}");
        v->addWidget(vars,1);
        auto *bottom=new QHBoxLayout;
        summary->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        bottom->addWidget(summary,1);
        bottom->addWidget(apply);
        v->addLayout(bottom);
        auto filter=[this]{
            for (int i=0;i<vars->topLevelItemCount();++i) {
                auto *r=vars->topLevelItem(i);
                const auto q=search->text().trimmed();
                r->setHidden((only->isChecked() && r->checkState(0)!=Qt::Checked)
                    || (!r->text(0).contains(q,Qt::CaseInsensitive) && !r->text(1).contains(q,Qt::CaseInsensitive)));
            }
        };
        connect(search,&QLineEdit::textChanged,this,filter);
        connect(only,&QCheckBox::toggled,this,filter);
        connect(vars,&QTreeWidget::itemChanged,this,[this,filter](QTreeWidgetItem *r,int col){
            if (col || ended) return;
            QSignalBlocker guard(vars);
            if (r->checkState(0)==Qt::Checked) {
                if (selected.size()>=8) {
                    r->setCheckState(0,Qt::Unchecked);
                    hint->setText("最多同时采集 8 路，请先取消一项。");
                    return;
                }
                if (!selected.contains(r)) selected.append(r);
            } else {
                selected.removeAll(r);
                r->setText(2,"—");
                r->setForeground(0,{});
            }
            filter();
            controls();
            if (revision && !count->value()) subscribe();
        });
        connect(apply,&QPushButton::clicked,this,[this]{subscribe();});
        return pane;
    }

    QWidget *scopePane() {
        auto *pane=new QWidget;
        auto *v=new QVBoxLayout(pane);
        v->setContentsMargins(4,2,4,2);
        v->setSpacing(3);
        auto *bar=new QHBoxLayout;
        rate->addItem("100 Hz",10000);
        rate->addItem("1 kHz",1000);
        rate->addItem("5 kHz · 实验",200);
        rate->addItem("10 kHz · 实验",100);
        rate->setToolTip("默认 100 Hz。高速档会增加设备开销，需按目标硬件验证。");
        cpu->setRange(-1,1023);
        cpu->setValue(-1);
        cpu->setSpecialValueText("自动");
        cpu->setToolTip("仅绑定设备端采样线程，需选择允许的逻辑 CPU 编号");
        count->setRange(0,600000);
        count->setSpecialValueText("连续");
        count->setSingleStep(1000);
        count->setToolTip("采集实际组数，到限自动停止。0 为连续。定长上限 60 万组。");
        for (int ms:{10,20,50,100,200,500,1000,2000,5000,10000,30000,60000})
            span->addItem(ms<1000?QString::number(ms)+" ms":QString::number(ms/1000)+" s",ms);
        span->setCurrentIndex(6);
        pause->setCheckable(true);
        auto *stacked=named(new QCheckBox("分轨"),"debugStacked");
        stacked->setChecked(true);
        bar->addWidget(rate);
        bar->addWidget(plain("组数"));
        bar->addWidget(count);
        bar->addWidget(plain("CPU"));
        bar->addWidget(cpu);
        bar->addWidget(budget,1);
        budget->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        bar->addWidget(stacked);
        bar->addWidget(span);
        bar->addWidget(pause);
        v->addLayout(bar);
        auto *info=new QHBoxLayout;
        legend->setTextFormat(Qt::RichText);
        legend->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        info->addWidget(legend,1);
        info->addWidget(measure);
        v->addLayout(info);
        chart->setObjectName("debugChart");
        chart->setMinimumHeight(132);
        v->addWidget(chart,1);
        scroll->setRange(0,10000);
        scroll->setValue(10000);
        scroll->setToolTip("历史时间窗 · 左键设游标 A，右键或 Shift + 左键设 B，滚轮缩放");
        v->addWidget(scroll);
        connect(stacked,&QCheckBox::toggled,chart,&WatchChart::setStacked);
        connect(span,&QComboBox::currentIndexChanged,this,[this]{plot();});
        connect(scroll,&QSlider::valueChanged,this,[this]{if (frozen || ended || live.complete()) plot();});
        connect(pause,&QPushButton::toggled,this,[this](bool hold){
            if (hold) frozen=live;
            else {frozen.reset();clearMarkers();}
            controls();
            plot();
        });
        auto options=[this]{
            if (!ended && revision && !single && live.samples() && !live.complete())
                hint->setText("参数待应用，点击「应用采集」切换到新设置");
            controls();
        };
        connect(count,&QSpinBox::valueChanged,this,options);
        connect(cpu,&QSpinBox::valueChanged,this,options);
        connect(rate,&QComboBox::currentIndexChanged,this,options);
        chart->zoom=[this](int delta){span->setCurrentIndex(std::clamp(span->currentIndex()+delta,0,span->count()-1));};
        chart->selectTime=[this](qint64 time,int index){
            if (!live.samples() && !frozen) return;
            if (!ended && !live.complete() && !frozen) pause->setChecked(true);
            const auto &view=frozen?*frozen:live;
            if (time<view.firstUs() || time>view.lastUs()) return;
            cursor=index;
            view.readings(time,&markers[index]);
            plot();
        };
        return pane;
    }

    void controls() {
        const bool ready=!ended && !live.variables().isEmpty();
        const bool picking=ready && !single && !frozen;
        vars->setEnabled(picking);
        rate->setEnabled(picking);
        count->setEnabled(picking);
        cpu->setEnabled(picking);
        apply->setEnabled(picking && !selected.isEmpty());
        apply->setText(revision?"应用采集":"开始采集");
        const bool armed=point && point->busy();
        targets->setEnabled(!armed);
        open->setEnabled(!armed && device && device->device().online);
        stop->setEnabled(!ended || armed);
        stop->setText(armed?(ended?"卸载断点":"停止全部"):"停止周期");
        load->setEnabled(!buildId.isEmpty() && owner && !single && (!point || !point->busy()));
        diag->setEnabled(!diagnostics.isEmpty());
        pause->setEnabled(frozen || (!ended && live.samples() && !live.complete()));
        pause->setText(frozen?(ended || live.complete()?"查看末帧":"继续显示"):"暂停显示");
        scroll->setEnabled(frozen || ended || live.complete());
        summary->setText(QString("目录 %1   ·   %2 / 8").arg(live.variables().size()).arg(selected.size()));
        const int period=rate->currentData().toInt();
        const double bytes=24+8*selected.size();
        const int groups=count->value()?count->value():60000000/period;
        const auto estimate=QString("%1 MB/s   ·   %2 MB / %3 s")
            .arg(bytes/period,0,'f',2).arg(bytes*groups/1e6,0,'f',2).arg(double(groups)*period/1e6,0,'g',5);
        budget->setText(selected.isEmpty()?QString():estimate);
        budget->setToolTip("按当前选项估算原始记录，未计批头和网络。连续模式显示 60 秒预算。\n"+estimate);
    }

    void clearMarkers() {
        markers[0]=markers[1]=-1;
        const QSignalBlocker b(scroll);
        scroll->setValue(10000);
        measure->setText("左键 A · 右键 B");
    }

    void subscribe() {
        if (ended || single || frozen) return;
        QList<int> ids;
        const int period=rate->currentData().toInt();
        const int groups=count->value();
        if (selected.empty() && groups) return;
        QByteArray command="FAST "+QByteArray::number(++revision)+' '+QByteArray::number(period)+' '+
            QByteArray::number(groups)+' '+QByteArray::number(cpu->value());
        {
            QSignalBlocker guard(vars);
            for (auto *r:selected) {
                const int id=r->data(0,Qt::UserRole).toInt();
                r->setForeground(0,FastHistory::color(int(ids.size())));
                ids.append(id);
                command+=' '+QByteArray::number(id);
            }
        }
        clearMarkers();
        if (!live.configure(revision,period,ids,groups)) return finish("无效的采集参数，请重新连接并选择变量");
        if (page->rawConfig) {
            QJsonArray selectedIds;
            for (const auto id:ids) selectedIds.append(id);
            const QJsonObject config{{"type","fast-config"},{"revision",int(revision)},
                {"periodUs",period},{"count",groups},{"cpu",cpu->value()},
                {"ids",selectedIds}};
            lastFastConfig=QJsonDocument(config).toJson(QJsonDocument::Compact);
            page->rawConfig(owner,lastFastConfig);
        }
        timingAge.invalidate();
        timing={};
        single=groups>0;
        {
            QMutexLocker lock(&feed->lock);
            feed->command=command+'\n';
        }
        controls();
        hint->setText(ids.empty()?"已取消订阅":"等待首批采样…");
        plot();
    }

    void plot() {
        const auto &view=frozen?*frozen:live;
        const int ms=span->currentData().toInt();
        const qint64 window=qint64(ms)*1000;
        const auto travel=std::max<qint64>(0,view.lastUs()-view.firstUs()-window);
        const auto end=view.lastUs()-qRound64(travel*(1.-scroll->value()/10000.));
        chart->setViewport(end,markers[0],markers[1]);
        chart->setData(view.traces(end,ms,chart->width()),ms);
        chart->setProperty("samples",qulonglong(view.samples()));
        chart->setProperty("channels",view.selected().size());
        chart->setProperty("lastUs",view.lastUs());
        const qint64 when=markers[cursor]>=0?markers[cursor]:end;
        const auto values=view.readings(when);
        QStringList lines;
        const QSignalBlocker guard(vars);
        vars->headerItem()->setText(2,markers[cursor]>=0?(cursor?"游标 B":"游标 A"):
                                    (frozen || ended || live.complete()?"历史值":"当前值"));
        for (int i=0;i<view.selected().size();++i) {
            const int id=view.selected().at(i);
            const auto value=values.value(i,"—");
            const auto &name=view.variables().at(id).name;
            auto *r=vars->topLevelItem(id);
            r->setText(2,value);
            r->setToolTip(2,value);
            lines.append(QString("<span style='color:%1'>● %2</span>").arg(FastHistory::color(i).name(),name.toHtmlEscaped()));
        }
        legend->setText(lines.join("&nbsp; &nbsp;"));
        if (markers[0]>=0 && markers[1]>=0)
            measure->setText(QString("A ↔ B   Δt %1 μs").arg(std::abs(markers[1]-markers[0])));
        else if (markers[cursor]>=0)
            measure->setText(QString("游标 %1    %2 μs").arg(cursor?"B":"A").arg(markers[cursor]-view.firstUs()));
        dirty=false;
    }
    void importSymbols() {
        if (!owner || buildId.isEmpty()) return;
        const auto path=QFileDialog::getOpenFileName(page,"选择匹配的独立 .debug 或未剥离 ELF",
                            settings.value("symbolFile/"+buildId).toString());
        if (path.isEmpty()) return;
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly) || file.size()<64 || file.size()>64*1024*1024) {
            hint->setText("无法打开调试文件，支持 64 MiB 内的 ELF。");
            return;
        }
        auto bytes=file.read(64*1024*1024);
        if (bytes.size()!=file.size() || debugBuildId(bytes)!=buildId) {
            hint->setText("文件损坏或 Build ID 不匹配，未上传。");
            return;
        }
        if (QMessageBox::question(page,"导入调试信息",
              QString("将调试文件上传到此设备账户下的 ~/.cache/embwave/symbols/，替换同 Build ID 的缓存，并重新连接目标进程。确认继续？\n%1").arg(buildId),
              QMessageBox::Yes|QMessageBox::No,QMessageBox::No)!=QMessageBox::Yes || !owner) return;
        settings.setValue("symbolFile/"+buildId,path);
        start(owner,key,identity,std::move(bytes),buildId);
    }

    void retire() {
        if (connection) connection->retired=true;
        connection.reset();
        if (worker) {
            worker->requestInterruption();
            worker->wait();
            delete worker;
            worker=nullptr;
        }
        feed.reset();
    }

    ~Impl() override { retire(); }

    void start(Session *s,ProcessKey process,QString name,QByteArray file={},QString id={}) {
        if (point->busy()) {
            QMessageBox::information(page,"采集点仍在工作","请先卸载当前硬件断点，再切换进程。");
            return;
        }
        SshConfig config;
        if (!s || !s->debugConfig(process,config)) {
            hint->setText("无法确认目标进程。请选择在线、未退出且身份已确认的进程。");
            return;
        }
        const bool autoRecovery=recoveryLaunching;
        retire();
        recoveryPending=false;
        recoveryLaunching=false;
        recoveryDevice=nullptr;
        recoveryIdentity.clear();
        recoveryBuildId.clear();
        if (!autoRecovery) expectedRecovery={};
        owner=s;connectionId=s->device().sessionId;
        key=process;identity=name;
        target->setText(name);
        target->setToolTip(Qt::convertFromPlainText(name));
        buildId.clear();diagnostics.clear();
        lastInfoConfig.clear();lastCatalogConfig.clear();lastFastConfig.clear();
        hint->setToolTip({});
        point->setTarget({},{});
        side->setCurrentIndex(0);
        lower->setCurrentIndex(0);
        source->clearTarget();
        revision=0;
        ended=false;
        single=false;
        live={};frozen.reset();
        selected.clear();
        {QSignalBlocker guard(vars);vars->clear();}
        search->clear();
        only->setChecked(false);
        pause->setChecked(false);
        clearMarkers();
        controls();
        plot();
        hint->setText(file.isEmpty()?"正在核对进程、调试信息与访问权限…":"校验并缓存外部符号…");
        connection=std::make_shared<Connection>(std::move(config));
        feed=std::make_shared<Feed>();
        worker=QThread::create([queue=feed,link=connection,file=std::move(file),id]() mutable {
            queue->run(link,std::move(file),id);
        });
        worker->start();
    }

    void finish(const QString &reason) {
        if (!ended && worker) worker->requestInterruption();
        ended=true;
        single=false;
        if (!frozen) plot();
        controls();
        hint->setToolTip({});
        hint->setText(reason);
    }

    void readMeta(const QJsonObject &obj) {
        buildId=obj["buildId"].toString().left(128);
        const auto exe=obj["exe"].toString(),symbol=obj["debugFile"].toString();
        point->setTarget(buildId,identity);
        diagnostics=QString("映像   %1\n架构   %2\nBuild ID   %3\n调试文件   %4\n%5\n%6\n%7\nPerf 执行断点独立检查授权与槽位，不依赖 Uprobe。\n选定指令后，命中快照面板会列出可观察的局部变量和不可用原因。")
             .arg(exe,obj["arch"].toString(),buildId,symbol.isEmpty()?(obj["embedded"].toBool()?"内嵌 DWARF":"未匹配"):symbol,
                  obj["symbolNote"].toString(),obj["probeNote"].toString(),obj["message"].toString());
        if (!exe.isEmpty() && (obj["embedded"].toBool() || !symbol.isEmpty())) {
            source->setTarget(exe,symbol,buildId,[link=connection](const SourceRequest &req) {
                if (link->retired) return SourceReply{{},"目标已切换"};
                return readSource(link->ssh,req);
            },connection->ssh.fingerprint);
        }
        controls();
    }

    void accept(QByteArrayView bytes) {
        if (bytes.startsWith("EWF1")) {
            if (!live.ingest(bytes)) return finish("高速批次无效或序号不连续，已停止以保护历史记录");
            if (page->rawFastBlock) page->rawFastBlock(owner,bytes.toByteArray(),live.lastDeviceNs());
            dirty=true;
            if (live.complete()) single=false;
            return;
        }
        auto obj=QJsonDocument::fromJson(bytes.toByteArray()).object();
        const auto kind=obj["type"].toString();
        if (kind=="info") {
            const auto incomingBuild=obj["buildId"].toString().left(128);
            if (expectedRecovery.process.pid &&
                !sameDebugRecoveryIdentity(expectedRecovery,{key,incomingBuild})) {
                expectedRecovery={};
                return finish("自动恢复检测到 Build ID 改变，未重建旧调试会话。");
            }
            expectedRecovery={};
            lastInfoConfig=bytes.toByteArray();
            if (page->rawConfig) page->rawConfig(owner,bytes.toByteArray());
            readMeta(obj);
            hint->setText(obj["symbolNote"].toString().left(160)+"  ·  正在检查只读通道");
        } else if (kind=="catalog") {
            const auto incomingBuild=obj["buildId"].toString().left(128);
            if (expectedRecovery.process.pid &&
                !sameDebugRecoveryIdentity(expectedRecovery,{key,incomingBuild})) {
                expectedRecovery={};
                return finish("自动恢复检测到 Build ID 改变，未重建旧调试会话。");
            }
            expectedRecovery={};
            if (obj["buildId"].toString()!=buildId && !buildId.isEmpty())
                return finish("诊断后目标映像改变，请重新选择进程");
            lastCatalogConfig=bytes.toByteArray();
            if (page->rawConfig) page->rawConfig(owner,bytes.toByteArray());
            if (diagnostics.isEmpty()) readMeta(obj);
            if (!live.catalog(obj)) return finish("高速协议或变量目录不兼容。请更新设备端授权启动器，或使用原有变量波形。");
            QSignalBlocker guard(vars);
            int idx=0;
            for (const auto &v:live.variables()) {
                auto *r=new QTreeWidgetItem(vars,{v.name,v.type,"—"});
                r->setData(0,Qt::UserRole,idx++);
                r->setCheckState(0,Qt::Unchecked);
                r->setToolTip(0,v.name);
            }
            diagnostics+="\n只读观察通道已通过授权。\n"+obj["note"].toString();
            hint->setText("已连接 · 勾选 Watch 变量进行周期采样，或在源码中选择一条指令设置采集点。");
            controls();
        } else if (kind=="error") {
            if (page->rawConfig) page->rawConfig(owner,bytes.toByteArray());
            if (diagnostics.isEmpty()) readMeta(obj);
            finish("周期观察已停止 · "+obj["message"].toString().left(350));
        } else if (kind!="idle") finish("未知的采集响应，已停止");
    }

    void drain() {
        if (connection && (!owner || owner->device().sessionId!=connectionId || !owner->device().online)) {
            if (owner && !ended &&
                (owner->device().sessionId!=connectionId || !owner->device().online) &&
                !buildId.isEmpty()) {
                recoveryDevice=owner;
                recoveryKey=key;
                recoveryIdentity=identity;
                recoveryBuildId=buildId;
                recoveryPending=true;
            }
            point->disconnectTarget();
            if (!ended) finish("原连接已结束，历史已冻结。请重新选择进程。");
            connection->retired=true;
            owner=nullptr;
            connection.reset();
            controls();
        }
        if (owner) resources->refresh(owner->device());
        if (!connection && !owner && recoveryPending) attemptRecovery();
        if (ended || !feed) return;
        QList<QByteArray> incoming;
        QString result;
        {
            QMutexLocker guard(&feed->lock);
            incoming.swap(feed->incoming);
            feed->bytes=0;
            result=feed->result;
        }
        for (const auto &bytes:incoming) {
            accept(bytes);
            if (ended) return;
        }
        if (!result.isEmpty()) return finish(result);
        if (!dirty) return;
        controls();
        const auto title=live.complete()?"定长完成":frozen?"暂停显示 · 后台采集":"实时";
        if (!timingAge.isValid() || timingAge.elapsed()>=500 || live.complete()) {
            timing=live.recentTiming();
            timingAge.start();
        }
        const bool above=timing.groups>=101 &&
            ((live.period()==1000 && (timing.jitterP99>100000 || timing.spanP99>30000)) ||
             (live.period()==100 && (timing.jitterP99>20000 || timing.spanP99>10000)));
        const auto warn=above?"    ·    P99 超预算，建议降频":live.missed()?"    ·    建议检查负载或降频":"";
        hint->setToolTip(QString("当前配置最近 %1 组，最多 4096 组。偏差为相邻读取间隔与设定周期之差的绝对值。\n"
                                 "1 kHz 参考上限 100 / 30 μs，10 kHz 参考上限 20 / 10 μs（偏差 / 跨度）。\n"
                                 "本次采集组内跨度峰值 %2 μs").arg(timing.groups).arg(live.spanPeakNs()/1000.,0,'f',2));
        hint->setText(QString("%1    %2 Hz / %3 Hz    %4 组    漏周期 %5    P99 偏差 %6 μs  ·  跨度 %7 μs%8")
             .arg(title).arg(live.rate(),0,'f',1).arg(1000000/live.period()).arg(live.samples())
             .arg(live.missed()).arg(timing.groups>1?QString::number(timing.jitterP99/1000.,'f',2):QString("—"))
             .arg(timing.spanP99/1000.,0,'f',2).arg(warn));
        if (!frozen && page->isVisible()) plot();
        else dirty=false;
    }
};

DebugPage::DebugPage(QWidget *parent):QWidget(parent),impl_(std::make_unique<Impl>(this)) {
    setObjectName("debugWorkspace");
}
DebugPage::~DebugPage()=default;
void DebugPage::emitRecordingConfig() {
    impl_->point->emitRecordingConfig();
    if (!impl_->owner || !rawConfig) return;
    for (const auto &payload:{impl_->lastInfoConfig,impl_->lastCatalogConfig,impl_->lastFastConfig})
        if (!payload.isEmpty()) rawConfig(impl_->owner,payload);
}
void DebugPage::stopConditional(const QString &reason) {
    impl_->point->stopConditional(reason);
}
void DebugPage::requestConditionSpoolDiscover() {
    impl_->point->requestConditionSpoolDiscover();
}
void DebugPage::requestConditionSpoolGetSession(const QString &sessionNonce,
                                                quint64 afterOrdinal,int limit,int maxBytes) {
    impl_->point->requestConditionSpoolGetSession(sessionNonce,afterOrdinal,limit,maxBytes);
}
void DebugPage::refresh(Session *s) {
    impl_->setDevice(s);
    if (impl_->live.complete() && !impl_->frozen && impl_->chart->property("lastUs").toLongLong()!=impl_->live.lastUs())
        impl_->plot();
}
void DebugPage::open(Session *s,const Process &p) {
    if (impl_->point->busy()) {
        QMessageBox::information(this,"采集点仍在工作","请先卸载当前硬件断点，再切换进程。");
        return;
    }
    impl_->setDevice(s,true);
    impl_->targets->setCurrentIndex(impl_->targets->findData(Impl::processId(p)));
    impl_->start(s,p.key(),s->profile().label()+"  /  "+p.name+"  ·  "+QString::number(p.pid));
}
void DebugPage::closeSession() {
    impl_->point->setTarget({},{});
    impl_->finish("已停止");
    impl_->retire();
    impl_->owner=nullptr;
    impl_->recoveryPending=false;
    impl_->recoveryLaunching=false;
    impl_->recoveryDevice=nullptr;
    impl_->recoveryIdentity.clear();
    impl_->recoveryBuildId.clear();
    impl_->expectedRecovery={};
    impl_->source->clearTarget();
    impl_->buildId.clear();
    impl_->diagnostics.clear();
    impl_->identity.clear();
    impl_->target->setText("尚未连接");
    impl_->live={};
    impl_->frozen.reset();
    impl_->selected.clear();
    impl_->vars->clear();
    impl_->pause->setChecked(false);
    impl_->clearMarkers();
    impl_->controls();
    impl_->plot();
}
} // namespace monitor
