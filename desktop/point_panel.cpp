#include "point_panel.h"
#include "point_history.h"
#include "point_watch.h"
#include "source_view.h"

#include <QAbstractTableModel>
#include <QCheckBox>
#include <QComboBox>
#include <QDockWidget>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QMessageBox>
#include <QMutexLocker>
#include <QPainter>
#include <QPushButton>
#include <QSpinBox>
#include <QSplitter>
#include <QStackedWidget>
#include <QTabWidget>
#include <QTableView>
#include <QThread>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>
#include <limits>
#include <utility>

namespace monitor {
namespace {
template<typename T> T *id(T *item,const char *name) {item->setObjectName(name);return item;}
QLabel *text(const QString &value,const char *name="muted") {
    auto *w=id(new QLabel(value),name);
    w->setTextFormat(Qt::PlainText);
    return w;
}
QString hex(quint64 n) {return "0x"+QString::number(n,16);}
QString location(const SourcePoint &p) {return QFileInfo(p.path).fileName()+":"+QString::number(p.line);}
QString fixedUs(quint64 ns) {
    return QString::number(ns/1000)+"."+QString::number(ns%1000).rightJustified(3,'0');
}

struct Channel {
    QMutex mutex;
    QList<QByteArray> frames;
    QByteArray pending;
    qsizetype bytes=0;
    QString result;

    void send(QByteArray line) {
        QMutexLocker lock(&mutex);
        pending+=line+'\n';
    }
    void run(SshConfig config) {
        config.point=true;
        SshCallbacks cb;
        cb.cancelled=[] {return QThread::currentThread()->isInterruptionRequested();};
        cb.pathUpdate=[this] {
            QMutexLocker lock(&mutex);
            return std::exchange(pending,{});
        };
        cb.frame=[this](QByteArray data,QString) {
            QMutexLocker lock(&mutex);
            if (frames.size()>=512 || bytes+data.size()>4*1024*1024) {
                result="事件缓冲区已满。请减少命中频率或增大抽样间隔。";
                return false;
            }
            bytes+=data.size();
            frames.append(std::move(data));
            return true;
        };
        const auto r=runSsh(config,cb);
        config.password.fill(0);
        QMutexLocker lock(&mutex);
        if (result.isEmpty()) result=r.message.isEmpty()?"事件通道已关闭":r.message;
    }
};

// Bound visible history without confusing view eviction with acquisition loss.
class EventTable final : public QAbstractTableModel {
    std::deque<PointEvent> rows;
    QStringList fields;
    quint64 origin=0;
    int tid=0;
public:
    using QAbstractTableModel::QAbstractTableModel;
    void show(const PointHistory &log,int thread,const QStringList &names) {
        if (fields==names && tid==thread && origin==log.origin() && rows.size()==log.events().size()
                && (rows.empty() || rows.back().ordinal==log.received())) return;
        beginResetModel();
        rows=log.events();
        fields=names;
        origin=log.origin();
        tid=thread;
        endResetModel();
    }
    int rowCount(const QModelIndex &p={}) const override {return p.isValid()?0:int(rows.size());}
    int columnCount(const QModelIndex &p={}) const override {return p.isValid()?0:5+int(fields.size());}
    QVariant headerData(int section,Qt::Orientation orientation,int role) const override {
        static const QStringList headings{"接收序号","相对时间 / μs","间隔 / μs","TID","CPU"};
        if(role==Qt::DisplayRole && orientation==Qt::Horizontal)
            return section<5?headings.value(section):fields.value(section-5);
        return {};
    }
    QVariant data(const QModelIndex &i,int role) const override {
        if (!i.isValid() || i.row()>=int(rows.size())) return {};
        const auto &v=rows[rows.size()-1-i.row()];
        if (i.column()>=5) {
            const auto &value=v.values.at(i.column()-5);
            if (role==Qt::ToolTipRole || role==Qt::DisplayRole) return value.isNull()?QString("缺测"):value;
            if (role==Qt::ForegroundRole && !value.isNull())
                return FastHistory::color(i.column()-5);
        }
        if (role==Qt::ToolTipRole) return QString("设备单调时间 %1 ns\n序号为实际接收顺序，间隔取相邻的两条记录。").arg(v.ns);
        if (role==Qt::TextAlignmentRole) return int(Qt::AlignCenter);
        if (role!=Qt::DisplayRole) return {};
        switch(i.column()) {
        case 0:return QString::number(v.ordinal);
        case 1:return fixedUs(v.ns-origin);
        case 2:return v.ordinal>1?fixedUs(v.delta):QString("—");
        case 3:return tid;
        case 4:return v.cpu;
        default:return {};
        }
    }
};

class IntervalPlot final : public QWidget {
    std::deque<PointEvent> rows;
    quint64 span=1000000000;
public:
    explicit IntervalPlot() {
        setMinimumSize(180,104);
        setToolTip("横轴为设备单调时间，顶栏短线表示实收事件。下方显示相邻记录的间隔，包含抽样和缺测影响。");
    }
    void showEvents(const PointHistory &log,int ms) {
        rows=log.events();
        span=quint64(ms)*1000000;
        update();
    }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        const auto pal=palette();
        const bool dark=pal.base().color().lightness()<128;
        const auto ink=dark?QColor("#35d7c5"):QColor("#007c79");
        p.fillRect(rect(),pal.base());
        p.setPen(pal.mid().color());
        p.drawRect(rect().adjusted(0,0,-1,-1));
        if (rows.empty()) {
            p.setPen(pal.placeholderText().color());
            p.drawText(rect(),Qt::AlignCenter,"等待采集点命中");
            return;
        }
        const QRectF graph(78,36,width()-94,height()-61);
        const quint64 now=rows.back().ns;
        const auto first=std::lower_bound(rows.begin(),rows.end(),now>span?now-span:0,
            [](const PointEvent &e,quint64 ns){return e.ns<ns;});
        quint64 maxDelta=1;
        for(auto i=first;i!=rows.end();++i) maxDelta=std::max(maxDelta,i->delta);
        const double top=maxDelta*1.12;
        p.setPen(pal.placeholderText().color());
        p.drawText(9,21,"实收事件");
        for(int j=0;j<=4;++j) {
            const double x=graph.left()+graph.width()*j/4;
            p.setPen(pal.mid().color());
            p.drawLine(QPointF(x,6),QPointF(x,graph.bottom()));
            p.setPen(pal.placeholderText().color());
            const auto ms=(4-j)*span/4000000.;
            if (j==0 || j==4 || (graph.width()>220 && (j==2 || graph.width()>360)))
                p.drawText(QRectF(x-(j==4?65:40),graph.bottom()+3,j==4?71:80,21),
                    (j==4?Qt::AlignRight:Qt::AlignHCenter)|Qt::AlignVCenter,
                    j==4?QString("0 ms"):QString("−%1 ms").arg(ms));
        }
        for(int j=0;j<=2;++j) {
            const double y=graph.bottom()-j*graph.height()/2;
            p.setPen(pal.mid().color());
            p.drawLine(QPointF(graph.left(),y),QPointF(graph.right(),y));
            p.setPen(pal.placeholderText().color());
            p.drawText(QRectF(0,y-10,72,20),Qt::AlignRight|Qt::AlignVCenter,
                QString::number(j*top/2000.,'g',4)+" μs");
        }
        const auto xAt=[&](quint64 t){return graph.right()-(now-t)*graph.width()/span;};
        p.setPen(ink);
        for(auto i=first;i!=rows.end();++i) {
            const auto x=xAt(i->ns);
            p.drawLine(QPointF(x,8),QPointF(x,25));
        }
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);
        p.setBrush(pal.link());
        for (auto i=first;i!=rows.end();++i)
            if(i->ordinal>1) p.drawEllipse(QPointF(xAt(i->ns),graph.bottom()-graph.height()*i->delta/top),2,2);
    }
};
} // namespace

struct PointPanel::Impl : QObject {
    enum Phase { Closed, Loading, LoadingLocals, Ready, Arming, Active, Disarming };
    Phase phase=Closed;
    PointPanel *host;
    SourceView *source;
    QTabWidget *right,*bottom;
    QWidget *settings=new QWidget,*output=new QWidget;
    QLabel *title=text("请在源码中设置采集点","pointTitle");
    QLabel *address=text({},"pointAddress");
    QLabel *operation=text({},"pointInstruction");
    QLabel *state=text({},"pointStatus");
    QLabel *timing=text({},"pointTiming");
    QLabel *summary=text({},"pointSummary");
    QLabel *outputTitle=text({},"pointOutputTitle");
    QLabel *cursor=text({},"pointCursor");
    QLabel *legend=text({},"pointLegend");
    PointWatch *watch=new PointWatch;
    QComboBox *view=id(new QComboBox,"pointView");
    QCheckBox *stacked=id(new QCheckBox("分轨"),"pointStacked");
    WatchChart *scope=id(new WatchChart,"pointScope");
    QStackedWidget *charts=new QStackedWidget;
    QList<PointField> capture;
    QStringList fieldNames;
    bool catalogReady=false;
    quint64 markers[2]={};
    int current=0;
    qint64 endUs=0;
    qint64 drawnEnd=0;
    int drawnSpan=0;
    quint64 drawnLast=0;
    QComboBox *threads=id(new QComboBox,"pointThread");
    QSpinBox *every=id(new QSpinBox,"pointEvery");
    QComboBox *span=id(new QComboBox,"pointSpan");
    QPushButton *refresh=id(new QPushButton("刷新线程"),"pointRefresh");
    QPushButton *arm=id(new QPushButton("开始采集"),"pointArm");
    QPushButton *stop=id(new QPushButton("卸载断点"),"pointDisarm");
    QPushButton *remove=id(new QPushButton("移除"),"pointRemove");
    QPushButton *pause=id(new QPushButton("暂停显示"),"pointPause");
    QTableView *table=id(new QTableView,"pointTable");
    EventTable *model=new EventTable(table);
    IntervalPlot *plot=id(new IntervalPlot,"pointPlot");
    std::optional<SourcePoint> point;
    QString build,identity,threadName;
    int tid=0,period=1;
    quint64 pc=0;
    PointHistory history;
    std::optional<PointHistory> frozen;
    QTimer timer;
    QElapsedTimer deadline,sinceRows;
    std::shared_ptr<Channel> channel;
    QThread *worker=nullptr;
    bool dirty=false;

    Impl(PointPanel *panel,SourceView *src,QTabWidget *r,QTabWidget *b)
        :host(panel),source(src),right(r),bottom(b) {
        auto *box=new QVBoxLayout(settings);
        box->setContentsMargins(9,6,9,5);
        box->setSpacing(3);
        auto *header=new QHBoxLayout;
        auto *mark=text("◆ A","live");
        header->addWidget(mark);
        title->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        title->setStyleSheet("font-size:15px;font-weight:600;");
        header->addWidget(title,1);
        header->addWidget(remove);
        box->addLayout(header);
        auto *line=new QHBoxLayout;
        for (auto *label:{address,operation}) {
            label->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
            label->setTextInteractionFlags(Qt::TextSelectableByMouse);
            line->addWidget(label,label==address?3:2);
        }
        box->addLayout(line);
        operation->setStyleSheet("color:palette(link);font:14px 'Consolas';");
        auto *trow=new QHBoxLayout;
        trow->addWidget(text("线程"));
        threads->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        threads->setMinimumContentsLength(7);
        threads->setPlaceholderText("请选择目标线程");
        trow->addWidget(threads,1);
        trow->addWidget(refresh);
        box->addLayout(trow);
        auto *opts=new QHBoxLayout;
        opts->addWidget(text("每"));
        every->setRange(1,1000000);
        every->setToolTip("按当前线程命中次数抽样。每次命中仍有断点异常开销。");
        opts->addWidget(every);
        opts->addWidget(text("次命中记录 1 次"));
        opts->addStretch();
        trow->addLayout(opts);
        box->addWidget(watch,1);
        auto *actions=new QHBoxLayout;
        actions->addWidget(arm,1);
        arm->setStyleSheet("QPushButton:enabled { color:palette(link);border-color:palette(link);font-weight:600; }");
        actions->addWidget(stop,1);
        box->addLayout(actions);
        state->setWordWrap(true);
        state->setTextInteractionFlags(Qt::TextSelectableByMouse);
        box->addWidget(state);
        timing->setTextInteractionFlags(Qt::TextSelectableByMouse);
        timing->setWordWrap(true);
        timing->setToolTip("统计最近最多 512 条实收事件，包含抽样和缺测影响。周期 Watch 的读权限与 Perf 授权独立。");
        box->addWidget(timing);

        auto *events=new QVBoxLayout(output);
        events->setContentsMargins(4,3,4,4);
        auto *bar=new QHBoxLayout;
        outputTitle->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        bar->addWidget(outputTitle,1);
        view->addItems({"事件间隔","快照示波器"});
        bar->addWidget(view);
        stacked->setChecked(true);
        bar->addWidget(stacked);
        for (int ms:{100,500,1000,2000,5000,10000})
            span->addItem(ms>=1000?QString("%1 s").arg(ms/1000):QString("%1 ms").arg(ms),ms);
        span->setCurrentIndex(2);
        bar->addWidget(span);
        bar->addWidget(pause);
        pause->setCheckable(true);
        events->addLayout(bar);
        auto *counts=new QHBoxLayout;
        counts->addWidget(summary,3);
        cursor->setAlignment(Qt::AlignRight|Qt::AlignVCenter);
        counts->addWidget(cursor,2);
        events->addLayout(counts);
        cursor->setToolTip("点表格或波形冻结到所选事件。左键 A，右键或 Shift + 左键 B，滚轮缩放窗口。");
        summary->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        summary->setToolTip("过滤 = 命中 − 按每 N 次应记录的组数。缺失在卸载后按应收 / 实收再次核对。图表和列表保留最近 16,384 条。");
        auto *split=new QSplitter;
        table->setModel(model);
        table->setSelectionMode(QAbstractItemView::SingleSelection);
        table->setSelectionBehavior(QAbstractItemView::SelectRows);
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table->verticalHeader()->hide();
        table->verticalHeader()->setDefaultSectionSize(23);
        table->setShowGrid(false);
        table->setAlternatingRowColors(true);
        table->setMinimumWidth(200);
        table->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
        table->horizontalHeader()->setMinimumSectionSize(50);
        table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
        table->horizontalHeader()->setSectionResizeMode(1,QHeaderView::Interactive);
        table->horizontalHeader()->setSectionResizeMode(2,QHeaderView::Interactive);
        table->setColumnWidth(1,142);
        table->setColumnWidth(2,112);
        scope->setMinimumHeight(118);
        auto *wave=new QWidget;
        auto *v=new QVBoxLayout(wave);
        v->setContentsMargins(0,0,0,0);
        v->setSpacing(2);
        legend->setTextFormat(Qt::RichText);
        legend->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        v->addWidget(legend);
        v->addWidget(scope,1);
        charts->addWidget(plot);
        charts->addWidget(wave);
        split->addWidget(charts);
        split->addWidget(table);
        split->setSizes({575,535});
        split->setChildrenCollapsible(false);
        events->addWidget(split,1);
        right->addTab(settings,"采集点");
        bottom->addTab(output,"单点事件");
        for(auto *tab:{right,bottom}) {
            tab->setDocumentMode(true);
            tab->setStyleSheet("QTabWidget::pane{border:none;} QTabBar::tab{background:palette(window);"
               "color:palette(placeholder-text);padding:4px 13px;border-bottom:2px solid palette(mid);}"
               "QTabBar::tab:selected{color:palette(link);border-bottom:2px solid palette(link);}");
        }
        connect(threads,&QComboBox::currentIndexChanged,this,[this]{controls();});
        connect(refresh,&QPushButton::clicked,this,[this]{loadThreads();});
        connect(arm,&QPushButton::clicked,this,[this]{confirm();});
        connect(stop,&QPushButton::clicked,this,[this]{disarm();});
        connect(remove,&QPushButton::clicked,this,[this]{reset();});
        connect(span,&QComboBox::currentIndexChanged,this,[this]{draw();});
        connect(view,&QComboBox::currentIndexChanged,this,[this](int i){
            charts->setCurrentIndex(i);
            stacked->setVisible(i==1);
            draw();
        });
        connect(stacked,&QCheckBox::toggled,scope,&WatchChart::setStacked);
        connect(table,&QTableView::pressed,this,[this](const QModelIndex &index){
            if (index.isValid()) selectRow(index.row());
        });
        connect(table,&QTableView::activated,this,[this](const QModelIndex &index){
            if (index.isValid()) selectRow(index.row());
        });
        scope->zoom=[this](int n){span->setCurrentIndex(std::clamp(span->currentIndex()+n,0,span->count()-1));};
        scope->selectTime=[this](qint64 t,int i){selectTime(t,i);};
        connect(pause,&QPushButton::toggled,this,[this](bool hold){
            if (hold) frozen=history;
            else {
                frozen.reset();
                clearMarkers();
            }
            pause->setText(hold?"继续显示":"暂停显示");
            draw();
            controls();
        });
        connect(&timer,&QTimer::timeout,this,[this]{drain();});
        timer.start(50);
        source->pointRequested=[this](const SourcePoint &p){select(p);};
        reset();
    }
    bool busy() const {return phase==Arming || phase==Active || phase==Disarming;}
    ~Impl() override {retire();}

    void retire() {
        if(worker) {
            worker->requestInterruption();
            worker->wait();
            delete worker;
            worker=nullptr;
        }
        channel.reset();
    }
    void status(Phase next,const QString &message) {
        phase=next;
        deadline.start();
        state->setText(message);
        state->setToolTip(message);
        source->setPoint(point,busy());
        controls();
        if (host->stateChanged) host->stateChanged();
    }
    void controls() {
        const bool connected=phase==Ready;
        watch->setEditable(connected);
        threads->setEnabled(connected);
        refresh->setEnabled(point && !build.isEmpty() && (connected || phase==Closed));
        arm->setEnabled(connected && threads->currentIndex()>=0);
        stop->setEnabled(phase==Active || phase==Arming);
        every->setEnabled(!busy());
        remove->setEnabled(point && !busy());
        pause->setEnabled(frozen || (busy() && history.received()));
        right->setTabText(1,busy()?"● 采集点 A":point?"采集点 A":"采集点");
        bottom->setTabText(1,busy()?"● 单点事件":"单点事件");
    }
    void clearMarkers() {
        markers[0]=markers[1]=0;
        current=0;
        endUs=0;
        table->clearSelection();
        table->scrollToTop();
    }
    void clearData(QList<PointField> fields={}) {
        frozen.reset();
        clearMarkers();
        drawnLast=0;
        capture=std::move(fields);
        fieldNames.clear();
        QStringList key;
        for (const auto &f:std::as_const(capture)) {
            const auto c=FastHistory::color(int(fieldNames.size()));
            fieldNames.append(f.name);
            const auto color=scope->palette().base().color().lightness()>128?c.darker(140):c;
            key.append(QString("<span style='color:%1'>■ &nbsp;%2</span>").arg(color.name(),f.name.toHtmlEscaped()));
        }
        legend->setText(key.join("&nbsp;&nbsp;&nbsp;"));
        legend->setToolTip(Qt::convertFromPlainText(fieldNames.join("  ·  ")));
        history=PointHistory(period,int(capture.size()));
        watch->clearValues();
        scope->setData({},span->currentData().toInt());
        view->setVisible(!capture.isEmpty());
        view->setCurrentIndex(capture.isEmpty()?0:1);
        stacked->setVisible(!capture.isEmpty());
        sinceRows.invalidate();
        pause->setChecked(false);
        pc=0;
        draw();
    }
    void reset() {
        retire();
        point.reset();
        watch->hide();
        watch->setFields({});
        catalogReady=false;
        threads->clear();
        tid=0;period=1;threadName.clear();
        every->setValue(1);
        clearData();
        title->setText("尚未设置采集点");
        title->setToolTip({});
        address->setText("Perf  ·  硬件执行断点");
        operation->clear();
        status(Closed,"在源码中选择可执行行，点击「设采集点」。有多个候选时请先指定一条指令。");
    }
    void select(const SourcePoint &p) {
        if (busy()) return;
        for (auto *tab:{right,bottom}) {
            tab->setCurrentIndex(1);
            if (auto *dock=qobject_cast<QDockWidget*>(tab->parentWidget())) {
                dock->show();dock->raise();
            }
        }
        // Reopening an existing point is navigation, including after a disconnect.
        if (point && build.isEmpty()) return;
        if (point==p) {
            source->setPoint(point,false);
            if (phase==Closed) loadThreads();
            return;
        }
        threads->clear();
        point=p;
        catalogReady=false; // LIST can reuse the channel, never the previous instruction's locations.
        watch->show();
        watch->setFields({},"正在解析指令位置…");
        tid=0;threadName.clear();
        clearData();
        title->setText(location(p));
        title->setToolTip(p.path);
        address->setText(QString("链接 %1     文件偏移 %2").arg(hex(p.pc),hex(p.offset)));
        operation->setText(p.instruction);
        operation->setToolTip(p.instruction);
        loadThreads();
    }
    void loadThreads() {
        if (!point || busy()) return;
        if (build.isEmpty()) return status(Closed,"无可验证的 Build ID，请重新连接具有构建标识的目标。");
        if (phase==Ready && channel) {
            status(Loading,"正在刷新线程…");
            channel->send("LIST");
            return;
        }
        retire();
        catalogReady=false;
        SshConfig cfg;
        if (!host->configure || !host->configure(cfg))
            return status(Closed,"无法确认目标身份，请重新连接进程。");
        channel=std::make_shared<Channel>();
        status(Loading,"正在核对映像并获取线程…");
        worker=QThread::create([c=channel,cfg=std::move(cfg)]() mutable {c->run(std::move(cfg));});
        worker->start();
    }
    void confirm() {
        if (phase!=Ready || !point || threads->currentIndex()<0 || !channel) return;
        if (!source->canArm(*point)) {
            state->setText("采集点已失效，请重新选择源码行。");
            return;
        }
        const auto id=threads->currentData().toInt();
        const auto stamp=threads->currentData(Qt::UserRole+1).toString();
        const auto name=threads->currentText();
        const int n=every->value();
        const auto selected=point;
        const auto expected=channel;
        const auto fields=watch->selection();
        QStringList names;
        QByteArrayList ids;
        for (const auto &f:fields) {
            names.append(f.name);
            ids.append(QByteArray::number(f.id));
        }
        const auto detail=fields.isEmpty()?QString("仅记录设备时间、线程、CPU 和指令地址。"):
            QString("同步快照 %1 项：%2\n由设备在同次命中的寄存器及必要的有限栈副本中取值。只传回所选值。")
                .arg(fields.size()).arg(names.join("、"));
        QMessageBox dialog(QMessageBox::Question,"启用硬件执行断点",{},
                           QMessageBox::Yes|QMessageBox::Cancel,settings);
        dialog.setObjectName("pointConfirm");
        dialog.setTextFormat(Qt::PlainText);
        dialog.setDefaultButton(QMessageBox::Cancel);
        dialog.setText(QString("%1\n%2\n%3   ·   %4\n%5\n\n每 %6 次命中记录 1 次，在指令执行前触发。"
            "\n占用该线程 1 个执行断点。每次命中都有额外开销，可能影响实时性。"
            "\n%7\n重新开始会清空上次事件。%8")
            .arg(identity,name,location(*point),hex(point->pc),point->instruction,QString::number(n),detail,
                point->verified?QString():QString("\n\n源码与构建版本未经验证，请确认对应关系。")));
        if (dialog.exec()!=QMessageBox::Yes || phase!=Ready || channel!=expected || point!=selected) return;
        if (!source->canArm(*point)) {
            state->setText("源码已变化，请重新选择采集点。");
            return;
        }
        tid=id;period=n;threadName=name;
        clearData(fields);
        status(Arming,"正在挂载断点…");
        channel->send("ARM "+build.toLatin1()+' '+QByteArray::number(tid)+' '+stamp.toLatin1()+' '+
                      QByteArray::number(point->offset)+' '+QByteArray::number(period)+
                      (ids.isEmpty()?QByteArray{}:' '+ids.join(',')));
    }
    void disarm() {
        if ((phase!=Active && phase!=Arming) || !channel) return;
        status(Disarming,"正在卸载并核对最终计数…");
        channel->send("DISARM");
    }
    void failed(QString reason) {
        const bool pending=busy();
        retire();
        status(Closed,reason.left(200)+(pending?"  ·  采集中断，未收到完整终态":""));
        draw();
    }
    void accept(const QByteArray &frame) {
        const auto obj=QJsonDocument::fromJson(frame).object();
        const auto type=obj["type"].toString();
        if (type=="idle") return;
        if (type=="error") return failed(obj["message"].toString("设备不支持该采集请求"));
        if (type=="threads" && phase==Loading) {
            if (obj["buildId"].toString()!=build || !obj["threads"].isArray())
                return failed("运行映像不匹配，请重新选择进程。");
            const auto oldId=threads->currentData().toInt();
            const auto oldStart=threads->currentData(Qt::UserRole+1).toString();
            int selected=-1;
            threads->clear();
            const auto list=obj["threads"].toArray();
            if (list.size()>65536) return failed("线程目录过大");
            for (const auto &item:list) {
                const auto t=item.toObject();
                const int id=t["tid"].toInt();
                const auto ticks=t["start"].toString();
                if (id<=0 || !ticks.toULongLong() || QString::number(ticks.toULongLong())!=ticks)
                    return failed("线程身份无效");
                auto name=t["name"].toString().simplified().left(64);
                threads->addItem(QString("%1   ·   TID %2").arg(name).arg(id),id);
                threads->setItemData(threads->count()-1,ticks,Qt::UserRole+1);
                if (id==oldId && ticks==oldStart) selected=threads->count()-1;
            }
            threads->setCurrentIndex(selected>=0?selected:(list.size()==1?0:-1));
            if (!catalogReady) {
                status(LoadingLocals,"正在按所选指令解析局部变量位置…");
                channel->send("LOCALS "+build.toLatin1()+' '+QByteArray::number(point->offset));
                return;
            }
            return ready();
        }
        if (type=="locals" && phase==LoadingLocals) {
            if (!point || obj["buildId"].toString()!=build || obj["offset"].toString()!=QString::number(point->offset))
                return failed("变量目录与所选指令不匹配，请重新选择采集点。");
            QString note;
            QList<PointField> fields;
            if (!parsePointFields(obj,fields,note)) return failed("局部变量目录无效，已关闭采集点通道。");
            watch->setFields(fields,note);
            catalogReady=true;
            ready();
            draw();
            return;
        }
        if (type=="armed" && (phase==Arming || (phase==Disarming && !pc))) {
            pc=obj["pc"].toString().toULongLong();
            if(!pc || obj["tid"].toInt()!=tid || obj["every"].toInt()!=period)
                return failed("挂载结果与选择不匹配");
            QJsonArray expected;
            for (const auto &f:std::as_const(capture)) expected.append(f.id);
            if ((obj.contains("ids") && !obj["ids"].isArray()) || obj["ids"].toArray()!=expected)
                return failed("挂载的变量与选择不匹配");
            address->setText(QString("运行 PC %1     文件偏移 %2").arg(hex(pc),hex(point->offset)));
            if(phase==Arming) status(Active,"已挂载  ·  等待该线程执行到所选指令。");
            dirty=true;
            return;
        }
        if ((phase==Active || phase==Disarming) && pc && (type=="events" || type=="done")) {
            const bool final=type=="done";
            auto before=history.received();
            if (!history.append(obj,final)) return failed("事件数据或计数无效，已关闭观察通道");
            if (before!=history.received()) sinceRows.start();
            if (final) {
                status(Ready,QString("断点已卸载   ·   命中 %1   ·   实收 %2   ·   缺失 %3")
                       .arg(history.hits()).arg(history.received()).arg(history.missing()));
            } else if (phase==Active) {
                state->setText(history.hits()?QString("●  正在采集   ·   %1   ·   每 %2 次命中记录 1 次")
                    .arg(threadName).arg(period):QString("已挂载   ·   暂无命中，请检查线程与指令位置。"));
                state->setToolTip(state->text());
            }
            dirty=true;
            controls();
            return;
        }
        failed("未知或乱序的事件响应，请重连目标。");
    }
    void ready() {
        status(Ready,!threads->count()?QString("未发现可用线程"):
            QString("%1 个线程   ·   可勾选变量，留空仅采集事件。").arg(threads->count()));
    }
    const PointHistory &displayed() const {return frozen?*frozen:history;}
    const PointEvent *eventAt(quint64 ordinal) const {
        const auto &rows=displayed().events();
        if (rows.empty() || ordinal<rows.front().ordinal || ordinal>rows.back().ordinal) return nullptr;
        return &rows[ordinal-rows.front().ordinal];
    }

    // WatchChart works in microseconds. Keep cursor identity and delta in the
    // original event domain: multiple records may share the same timestamp.
    qint64 timeUs(const PointEvent &e) const {
        return qint64((e.ns-displayed().origin())/1000)+1;
    }
    void mark(quint64 ordinal,int index) {
        if (!eventAt(ordinal)) return;
        if (!frozen && busy()) pause->setChecked(true);
        current=index;
        markers[index]=ordinal;
        draw();
        const auto &rows=displayed().events();
        const int row=int(rows.back().ordinal-ordinal);
        table->selectRow(row);
        table->scrollTo(model->index(row,0),QAbstractItemView::EnsureVisible);
    }
    void selectRow(int row) {
        if (capture.isEmpty() || row<0 || row>=model->rowCount()) return;
        mark(model->index(row,0).data().toULongLong(),0);
    }
    void selectTime(qint64 t,int index) {
        const auto &rows=displayed().events();
        if (rows.empty() || t<timeUs(rows.front()) || t>timeUs(rows.back())) return;
        auto nearest=std::lower_bound(rows.cbegin(),rows.cend(),t,
            [this](const auto &e,qint64 wanted){return timeUs(e)<wanted;});
        if (nearest!=rows.cbegin() && t-timeUs(*(nearest-1))<=timeUs(*nearest)-t) --nearest;
        mark(nearest->ordinal,index);
    }

    void plotSnapshot() {
        const auto &rows=displayed().events();
        const auto *focus=eventAt(markers[current]);
        const auto *a=eventAt(markers[0]),*b=eventAt(markers[1]);
        const auto *shown=focus?focus:rows.empty()?nullptr:&rows.back();
        const auto ordinal=shown?shown->ordinal:quint64(0);
        cursor->setProperty("ordinal",ordinal);
        scope->setProperty("ordinal",ordinal);
        scope->setProperty("channels",int(capture.size()));
        cursor->setVisible(!capture.isEmpty());
        if (!shown || capture.isEmpty()) {
            cursor->setText("等待命中");
            scope->setViewport(0);
            return;
        }
        watch->showEventValues(capture,*shown);
        QString label=QString("%1  #%2   ·   %3 μs").arg(focus?(current?"B":"A"):"Watch")
            .arg(ordinal).arg(fixedUs(shown->ns-displayed().origin()));
        if (a && b) label+="   Δt "+fixedUs(std::max(a->ns,b->ns)-std::min(a->ns,b->ns))+" μs";
        if (std::any_of(shown->values.cbegin(),shown->values.cend(),
                [](const auto &s){return s.isNull();})) label+="   ·   部分缺测";
        cursor->setText(label);
        if (view->currentIndex()!=1) return;
        const auto ms=span->currentData().toInt();
        const qint64 width=ms*1000;
        const auto now=timeUs(rows.back());
        if (!focus) endUs=now;
        else if (timeUs(*focus)<endUs-width || timeUs(*focus)>endUs)
            endUs=std::min(now,timeUs(*focus)+width/2);
        scope->setViewport(endUs,a?timeUs(*a):-1,b?timeUs(*b):-1);
        // During cursor drags the viewport and samples usually stay the
        // same. Avoid reparsing every value in the window on every move.
        if (drawnLast==rows.back().ordinal && drawnEnd==endUs && drawnSpan==ms) return;
        drawnLast=rows.back().ordinal;
        drawnEnd=endUs;
        drawnSpan=ms;

        auto begin=std::lower_bound(rows.cbegin(),rows.cend(),endUs-width,
            [this](const auto &e,qint64 t){return timeUs(e)<t;});
        auto end=std::upper_bound(begin,rows.cend(),endUs,
            [this](qint64 t,const auto &e){return t<timeUs(e);});
        QList<WatchTrace> traces;
        for(int i=0;i<capture.size();++i) {
            WatchTrace trace{capture.at(i).name,FastHistory::color(i),{}};
            trace.points.reserve(end-begin);
            for (auto it=begin;it!=end;++it) {
                const auto &value=it->values.at(i);
                // Plotting may round the ordinate. Always retain exact text
                // for integer offsets, hover readouts, Watch and the table.
                const auto y=value.isNull()?std::numeric_limits<double>::quiet_NaN():value.toDouble();
                trace.points.append({timeUs(*it),y,value});
            }
            traces.append(std::move(trace));
        }
        scope->setData(traces,ms);
    }
    void draw() {
        const auto &log=frozen?*frozen:history;
        const auto &rows=log.events();
        double rate=0;
        if (rows.size()>1) {
            const auto a=rows.size()>512?rows.size()-512:0;
            const auto duration=rows.back().ns-rows[a].ns;
            if(duration) rate=(rows.size()-a-1)*1e9/duration;
            const auto [lo,hi]=std::minmax_element(rows.begin()+a+1,rows.end(),
                [](const PointEvent &l,const PointEvent &r){return l.delta<r.delta;});
            timing->setText(QString("最近 %1 条记录   ·   相邻间隔 / μs\n最短 %2     平均 %3     最长 %4")
                .arg(rows.size()-a).arg(fixedUs(lo->delta),fixedUs(duration/(rows.size()-a-1)),fixedUs(hi->delta)));
        } else timing->setText("Perf 事件和 Watch 周期采样独立授权。");
        const QString speed=!frozen && busy() && sinceRows.isValid() && sinceRows.elapsed()>1500?
            QString("暂无新事件"):QString("%1 条/s").arg(rate,0,'f',1);
        outputTitle->setText(point?QString("◆ A    %1    ·    %2    ·    %3    ·    %4")
            .arg(location(*point),threadName.isEmpty()?"未开始":threadName,
                 frozen?"显示已暂停":busy()?"实时":log.finished()?"历史":log.received()?"中断 · 历史":"未采集",speed):
            QString("选择源码行并设置采集点以查看事件"));
        outputTitle->setToolTip("显示最近最多 512 条实收记录间的平均速率。横轴为设备时间，表格按接收倒序排列。");
        summary->setText(QString("命中   %1       已过滤   %2       实收   %3       %4   %5       限流   %6       已保留   %7")
            .arg(log.hits()).arg(log.filtered()).arg(log.received()).arg(log.finished()?"缺失":"已知缺失")
            .arg(log.missing()).arg(log.throttled()).arg(rows.size()));
        summary->setProperty("hits",log.hits());
        summary->setProperty("filtered",log.filtered());
        summary->setProperty("received",log.received());
        summary->setProperty("lost",log.missing());
        const bool resize=model->columnCount()!=5+fieldNames.size();
        model->show(log,tid,fieldNames);
        if (resize) {
            auto *header=table->horizontalHeader();
            header->setStretchLastSection(false);
            header->setSectionResizeMode(fieldNames.isEmpty()?QHeaderView::Stretch:QHeaderView::Interactive);
            for (int i:{1,2}) header->setSectionResizeMode(i,QHeaderView::Interactive);
            table->setColumnWidth(1,fieldNames.isEmpty()?142:106);
            table->setColumnWidth(2,fieldNames.isEmpty()?112:84);
            if (!fieldNames.isEmpty()) {
                table->setColumnWidth(0,66);
                table->setColumnWidth(3,57);
                table->setColumnWidth(4,50);
                for (int i=0;i<capture.size();++i) table->setColumnWidth(i+5,capture.at(i).bytes==8?148:86);
                header->setStretchLastSection(true);
            }
        }
        if (view->currentIndex()==0) plot->showEvents(log,span->currentData().toInt());
        plotSnapshot();
        dirty=false;
    }
    void drain() {
        if(!channel) return;
        QList<QByteArray> frames;
        QString result;
        {
            QMutexLocker lock(&channel->mutex);
            frames.swap(channel->frames);
            channel->bytes=0;
            result=channel->result;
        }
        for(const auto &f:frames) {
            accept(f);
            if(!channel) return;
        }
        if(!result.isEmpty()) return failed(result);
        if((phase==Arming || phase==Disarming || phase==Loading || phase==LoadingLocals) && deadline.elapsed()>25000)
            return failed("事件请求超时，已关闭观察通道");
        if(dirty && !frozen && (output->isVisible() || watch->isVisible() || !busy())) draw();
    }
};

PointPanel::PointPanel(SourceView *source,QTabWidget *right,QTabWidget *bottom)
    : d(std::make_unique<Impl>(this,source,right,bottom)) {}
PointPanel::~PointPanel()=default;
bool PointPanel::busy() const {return d->busy();}
void PointPanel::stop() {d->disarm();}
void PointPanel::setTarget(QString id,QString name) {
    d->build=std::move(id);
    d->identity=std::move(name);
    d->reset();
}
void PointPanel::disconnectTarget() {
    d->build.clear();
    if (d->channel || d->point) d->failed("原设备连接结束，保留历史。请重新选择进程。");
}
} // namespace monitor
