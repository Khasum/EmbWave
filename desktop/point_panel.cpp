#include "point_panel.h"
#include "condition_spool_dedup.h"
#include "point_group.h"
#include "frame_panel.h"
#include <QTreeWidget>
#include <QSignalBlocker>
#include <QSet>
#include "point_watch.h"
#include "source_view.h"

#include <QAbstractTableModel>
#include <QCheckBox>
#include <QComboBox>
#include <QDockWidget>
#include <QDoubleSpinBox>
#include <QDialog>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QFormLayout>
#include <QHeaderView>
#include <QInputDialog>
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
constexpr int maxAutoSpoolPages=1024;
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
    void run(SshConfig config,
             const std::function<SshResult(const SshConfig&,const SshCallbacks&)> &transport) {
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
        const auto r=transport(config,cb);
        config.password.fill(0);
        QMutexLocker lock(&mutex);
        if (result.isEmpty()) result=r.message.isEmpty()?"事件通道已关闭":r.message;
    }
};

// Bound visible history without confusing view eviction with acquisition loss.
class EventTable final : public QAbstractTableModel {
    std::deque<PointEvent> rows;
    QString tag;
    QStringList fields;
    quint64 origin=0;
    int tid=0;
public:
    using QAbstractTableModel::QAbstractTableModel;
    void show(const QString &point,const PointHistory &log,int thread,const QStringList &names) {
        if (tag==point && fields==names && tid==thread && origin==log.origin() && rows.size()==log.events().size()
                && (rows.empty() || rows.back().ordinal==log.received())) return;
        beginResetModel();
        tag=point;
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
    enum Phase { Closed, Loading, LoadingLocals, Ready, Measuring, Validating, Arming, Active, Disarming };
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
    PointGroup group;
    QByteArray lastConfig;
    QByteArray lastFrameConfig;
    FramePanel *frames=new FramePanel(group);
    QPushButton *frameConfigure=id(new QPushButton("帧关联…"),"frameConfigure");
    QPushButton *frameLocate=id(new QPushButton("定位帧"),"frameLocate");
    QPushButton *conditional=id(new QPushButton("条件录制…"),"pointConditional");
    QPushButton *spoolFetch=id(new QPushButton("取回设备段"),"pointSpoolFetch");
    QPushButton *spoolDiscover=id(new QPushButton("发现历史段"),"pointSpoolDiscover");
    QList<FrameLane> pendingLanes;
    bool missingFrame=false;
    QString linkedPoint;
    PointTrack empty;
    QString selected,build,identity;
    QStringList pendingQueries;
    bool autoStart=false;
    bool binding=false;
    bool queuedStop=false;
    QTimer timer;
    QElapsedTimer deadline;
    QTreeWidget *list=id(new QTreeWidget,"pointList");
    QLabel *budget=text({},"pointBudget");
    QLabel *mark=text("◆ A","live");
    QPushButton *duplicate=id(new QPushButton("复制到线程"),"pointDuplicate");
    QPushButton *probe=id(new QPushButton("检测槽位"),"pointProbe");
    QPushButton *stopOne=id(new QPushButton("卸载本点"),"pointStopOne");
    std::shared_ptr<Channel> channel;
    QThread *worker=nullptr;
    bool dirty=false;
    bool conditionalActive=false;
    bool deviceConditionPending=false;
    bool deviceConditionalActive=false;
    bool deviceConditionStopPending=false;
    ConditionalPointRule pendingDeviceRule;
    ConditionalPointRule activeDeviceRule;
    quint64 spoolCursor=0;
    QString spoolSession;
    bool spoolHasMore=false;
    bool spoolAutoPage=false;
    int spoolPageCount=0;
    ConditionSpoolDedup liveSpoolSegments;
    bool scheduledSpoolDiscover=false;

    Impl(PointPanel *panel,SourceView *src,QTabWidget *r,QTabWidget *b)
        :host(panel),source(src),right(r),bottom(b) {
        auto *box=new QVBoxLayout(settings);
        box->setContentsMargins(9,6,9,5);
        box->setSpacing(3);
        auto *header=new QHBoxLayout;

        mark->setMinimumWidth(36);
        header->addWidget(mark);
        title->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        title->setStyleSheet("font-size:15px;font-weight:600;");
        header->addWidget(title,1);
        header->addWidget(frameConfigure);
        frameConfigure->setToolTip("勾选各点 Watch 的整数变量后，指定业务键和阶段顺序。");
        header->addWidget(conditional);
        conditional->setToolTip("对已运行采集点的一个局部变量设置阈值，显式写入条件段。需要先开始全量录制。");
        header->addWidget(spoolFetch);
        spoolFetch->setToolTip("从设备端有界条件 spool 取回尚未写入本地录制的段。每次按当前序号继续分页，不影响实时采样。");
        header->addWidget(spoolDiscover);
        spoolDiscover->setToolTip("按目标进程身份发现 collector 重启前保留的条件 spool 会话。历史段取回需要当前设备正在录制。");
        header->addWidget(duplicate);
        header->addWidget(remove);
        duplicate->setToolTip("复制该指令、变量和抽样规则，另选一个线程。也可点击其他源码行添加新点。");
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
        actions->addWidget(probe);
        actions->addWidget(arm,1);
        actions->addWidget(stopOne);
        probe->setToolTip("对勾选的每个线程临时申请未启用的执行断点，立即释放。开始时会再次检查。");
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
        list->setColumnCount(9);
        list->setHeaderLabels({"启用","采集位置","线程 / TID","每 N 次","变量","状态","命中","实收","缺失"});
        list->setRootIsDecorated(false);
        list->setAlternatingRowColors(true);
        list->setUniformRowHeights(true);
        list->setSelectionMode(QAbstractItemView::SingleSelection);
        list->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
        list->header()->setStretchLastSection(false);
        for(int col:{1,2,4}) list->header()->setSectionResizeMode(col,QHeaderView::Stretch);
        for(int col:{0,3,5,6,7,8}) list->setColumnWidth(col,col==0?69:col==3?61:col==5?114:91);
        list->setStyleSheet("QTreeView::item{min-height:21px;}");
        list->setToolTip("勾选下次要启用的点。点击一行查看对应源码、变量和记录。运行中本表持续计数。");
        events->addWidget(list);
        auto *bar=new QHBoxLayout;
        outputTitle->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        bar->addWidget(outputTitle,3);
        budget->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        budget->setAlignment(Qt::AlignRight|Qt::AlignVCenter);
        bar->addWidget(budget,2);
        view->addItems({"事件间隔","快照示波器"});
        bar->addWidget(view);
        stacked->setChecked(true);
        bar->addWidget(stacked);
        for (int ms:{100,500,1000,2000,5000,10000})
            span->addItem(ms>=1000?QString("%1 s").arg(ms/1000):QString("%1 ms").arg(ms),ms);
        span->setCurrentIndex(2);
        bar->addWidget(span);
        bar->addWidget(frameLocate);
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
        bottom->addTab(frames,"帧关联");
        frames->selected=[this](const QString &tag,quint64 ordinal){showFrame(tag,ordinal);};
        frames->resumed=[this]{releaseFrame();};
        connect(frameConfigure,&QPushButton::clicked,this,[this]{
            if (phase==Ready && frames->configure()) {
                lastFrameConfig=frames->configuration(build);
                if (host->rawConfig) host->rawConfig(lastFrameConfig);
                edited();
                message(frames->configured()?frames->description():"下轮不进行帧关联。");
            }
        });
        connect(conditional,&QPushButton::clicked,this,[this] {
            if (conditionalActive) {
                stopConditionalCapture("用户停止");
            } else openConditionalCapture();
        });
        connect(spoolFetch,&QPushButton::clicked,this,[this] {
            spoolAutoPage=false;
            if (phase==Ready && !spoolSession.isEmpty()) {
                host->requestConditionSpoolGetSession(spoolSession,spoolCursor,64,256*1024);
                message(QString("正在继续取回历史设备条件段 · 从序号 %1 开始").arg(spoolCursor+1));
            } else {
                host->requestConditionSpoolGet(spoolCursor,64,256*1024);
                message(QString("正在取回设备条件段 · 从序号 %1 开始").arg(spoolCursor+1));
            }
        });
        connect(spoolDiscover,&QPushButton::clicked,this,[this] {
            host->requestConditionSpoolDiscover();
            message("正在发现设备条件 spool 历史会话…");
        });
        connect(frameLocate,&QPushButton::clicked,this,[this]{
            const auto ordinal=scope->property("ordinal").toULongLong();
            if (frames->locate(selected,ordinal)) bottom->setCurrentWidget(frames);
            else message("此事件缺少有效业务键或已滚出帧历史。");
        });
        connect(bottom,&QTabWidget::currentChanged,this,[this](int){
            if (bottom->currentWidget()==frames) frames->revisit();
            else if (missingFrame) releaseFrame();
        });
        for(auto *tab:{right,bottom}) {
            tab->setDocumentMode(true);
            tab->setStyleSheet("QTabWidget::pane{border:none;} QTabBar::tab{background:palette(window);"
               "color:palette(placeholder-text);padding:4px 13px;border-bottom:2px solid palette(mid);}"
               "QTabBar::tab:selected{color:palette(link);border-bottom:2px solid palette(link);}");
        }
        connect(threads,&QComboBox::currentIndexChanged,this,[this]{
            if (!binding && phase==Ready) {
                auto &t=currentTrack();
                t.tid=threads->currentData().toInt();
                t.start=threads->currentData(Qt::UserRole+1).toString();
                t.thread=t.tid?threads->currentText():QString();
                group.budget.clear();
                edited();
            }
        });
        connect(every,&QSpinBox::valueChanged,this,[this](int n){
            if (!binding && phase==Ready) {currentTrack().every=n;edited();}
        });
        connect(watch->findChild<QTreeWidget*>("pointLocals"),&QTreeWidget::itemChanged,this,[this]{
            if (!binding && phase==Ready) {currentTrack().chosen=watch->selection();edited();}
        });
        connect(list,&QTreeWidget::itemChanged,this,[this](QTreeWidgetItem *item,int col){
            if (col!=0 || phase!=Ready) return;
            if (auto *t=group.find(item->data(0,Qt::UserRole).toString())) {
                t->enabled=item->checkState(0)==Qt::Checked;
                edited();
            }
        });
        connect(list,&QTreeWidget::currentItemChanged,this,[this](QTreeWidgetItem *item){
            if (item) focus(item->data(0,Qt::UserRole).toString(),true);
        });
        connect(duplicate,&QPushButton::clicked,this,[this]{copyPoint();});
        connect(probe,&QPushButton::clicked,this,[this]{measure(false);});
        connect(stopOne,&QPushButton::clicked,this,[this]{disarmOne();});
        connect(refresh,&QPushButton::clicked,this,[this]{loadThreads();});
        connect(arm,&QPushButton::clicked,this,[this]{confirm();});
        connect(stop,&QPushButton::clicked,this,[this]{disarm();});
        connect(remove,&QPushButton::clicked,this,[this]{removePoint();});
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
            auto &t=currentTrack();
            if (!hold) {missingFrame=false;linkedPoint.clear();}
            if (hold) t.frozen=t.history;
            else {
                t.frozen.reset();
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
    bool busy() const {return phase==Arming || phase==Active || phase==Disarming ||
        phase==Validating || (phase==Measuring && autoStart);}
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
    PointTrack &currentTrack() {
        auto *t=group.find(selected);
        return t?*t:empty;
    }
    const PointTrack &currentTrack() const {
        auto it=group.tracks.find(selected);
        return it==group.tracks.end()?empty:it->second;
    }
    bool navigating() const {
        return phase==Ready || phase==Active || phase==Closed;
    }
    void syncMarks() {
        QList<SourceMark> marks;
        for (const auto &[key,t]:group.tracks) marks.append({t.source,key,t.running});
        source->setPoints(marks,selected,busy());
    }
    void message(const QString &s) {
        state->setText(s);
        state->setToolTip(s);
    }
    QByteArray deviceConditionCommand(const ConditionalPointRule &rule) const {
        const auto &capture=rule.capture;
        return "CONDITION "+rule.tag.toLatin1()+' '+QByteArray::number(rule.fieldIndex)+' '+
            QByteArray::number(int(capture.comparator))+' '+
            QString::number(capture.threshold,'g',17).toLatin1()+' '+
            QByteArray::number(capture.preWindowNs)+' '+
            QByteArray::number(capture.postWindowNs)+' '+
            QByteArray::number(capture.cooldownNs)+' '+
            QByteArray::number(capture.repeat?1:0)+' '+
            QByteArray::number(capture.historyCapacity);
    }
    QByteArray deviceConditionOff(const QString &tag) const {
        return "CONDITION-OFF "+tag.toLatin1();
    }
    void requestSpool(const QByteArray &command) {
        if (!channel) {
            message("条件 spool 通道未连接");
            return;
        }
        channel->send(command);
    }
    static bool jsonU64(const QJsonValue &value,quint64 &out) {
        if (!value.isString()) return false;
        bool ok=false;
        const auto parsed=value.toString().toULongLong(&ok);
        if (!ok) return false;
        out=parsed;
        return true;
    }
    void status(Phase next,const QString &s) {
        phase=next;
        if (next==Active && !spoolSession.isEmpty()) {
            spoolSession.clear();
            spoolCursor=0;
            spoolHasMore=false;
            spoolAutoPage=false;
            spoolPageCount=0;
        }
        deadline.start();
        message(s);
        syncMarks();
        controls();
        if (next==Ready && scheduledSpoolDiscover && channel) {
            scheduledSpoolDiscover=false;
            requestSpool("CONDITION-SPOOL DISCOVER");
            message("正在自动发现重连前的条件 spool 历史会话…");
        }
        if (host->stateChanged) host->stateChanged();
    }
    void updateList() {
        const QSignalBlocker guard(list);
        const auto count=int(group.tracks.size());
        if (list->topLevelItemCount()!=count) {
            list->clear();
            for (int i=0;i<count;++i) new QTreeWidgetItem(list);
            list->setFixedHeight(30+std::min(4,count)*24);
        }
        list->setVisible(count>1 || (count==1 && !group.tracks.begin()->second.enabled));
        int i=0;
        for (const auto &[key,t]:group.tracks) {
            auto *item=list->topLevelItem(i++);
            item->setData(0,Qt::UserRole,key);
            item->setFlags(item->flags().setFlag(Qt::ItemIsUserCheckable,phase==Ready));
            item->setCheckState(0,t.enabled?Qt::Checked:Qt::Unchecked);
            item->setText(0,key);
            item->setText(1,location(t.source));
            item->setToolTip(1,Qt::convertFromPlainText(t.source.path+"\n"+hex(t.source.pc)+"   "+t.source.instruction));
            item->setText(2,t.tid?t.thread:"选择线程");
            item->setText(3,QString::number(t.every));
            QStringList names;
            for (const auto &f:t.chosen) names.append(f.name);
            item->setText(4,names.isEmpty()?"仅事件":names.join(", "));
            item->setToolTip(4,Qt::convertFromPlainText(item->text(4)));
            const bool error=t.enabled && !t.error.isEmpty();
            item->setText(5,error?"中断":t.stopping?"正在卸载":t.running?"● 采集中":
                !t.enabled?"未启用":t.history.finished()?"已卸载":!t.tid?"未选线程":"待采集");
            item->setForeground(5,error?QBrush(QColor("#e98047")):t.running?
                QBrush(list->palette().link()):QBrush());
            item->setToolTip(5,Qt::convertFromPlainText(error?t.error:
                (t.recordedTid?QString("上次记录 %1，每 %2 次采集").arg(t.recordedThread).arg(t.recordedEvery):item->text(5))));
            item->setText(6,QString::number(t.history.hits()));
            item->setText(7,QString::number(t.history.received()));
            item->setText(8,QString::number(t.history.missing()));
            for(int j:{3,6,7,8}) item->setTextAlignment(j,Qt::AlignCenter);
            if (key==selected && list->currentItem()!=item) list->setCurrentItem(item);
        }
        const auto &t=currentTrack();
        QStringList details;
        QString line;
        const auto required=group.demand();
        for(auto it=required.cbegin();it!=required.cend();++it) {
            const int tid=it.key();
            const auto available=group.budget.constFind(tid);
            const auto cap=available==group.budget.cend()?QString("?"):
                (available->capped?QString("≥"):QString())+QString::number(available->available);
            int used=0;
            for(const auto &[key,v]:group.tracks) if (v.running && v.tid==tid) ++used;
            const auto info=QString("TID %1   %2 %3 / %4").arg(tid).arg(group.running()?"已挂":"需要")
                .arg(group.running()?used:it.value()).arg(cap);
            details.append(info);
            if (tid==t.tid) line=info;
        }
        budget->setText(line.isEmpty()?"":QString("执行槽位   ·   ")+line);
        budget->setToolTip("分母为最近检测时该线程可分配的执行断点数，其他调试器可能随后占用。\n"+details.join('\n'));
        budget->setProperty("available",group.budget.contains(t.tid)?group.budget.value(t.tid).available:-1);
        budget->setProperty("required",required.value(t.tid));
        budget->setProperty("running",group.running());
    }
    void controls() {
        const bool connected=phase==Ready;
        const auto &t=currentTrack();
        const bool multi=group.tracks.size()>1;
        const bool valid=connected && group.validate(false).isEmpty();
        frameConfigure->setVisible(multi);
        frameConfigure->setEnabled(connected);
        frameConfigure->setText(frames->configured()?"帧关联 ✓":"帧关联…");
        conditional->setEnabled(conditionalActive ||
            (!deviceConditionPending && !deviceConditionStopPending && phase==Active));
        const auto conditionalText=deviceConditionPending?QStringLiteral("正在设备布防…"):
            (deviceConditionStopPending?QStringLiteral("正在停止设备条件…"):
             (conditionalActive?QStringLiteral("停止条件录制"):QStringLiteral("条件录制…")));
        conditional->setText(conditionalText);
        const bool historicalMore=phase==Ready && channel && !spoolSession.isEmpty() && spoolHasMore;
        const bool liveFetch=phase==Active && channel && spoolSession.isEmpty();
        spoolFetch->setEnabled(historicalMore || liveFetch);
        spoolDiscover->setEnabled(phase==Ready && channel);
        const bool linked=!group.frames.lanes().isEmpty();
        bottom->setTabVisible(bottom->indexOf(frames),linked);
        frameLocate->setVisible(linked);
        watch->setEditable(connected);
        threads->setEnabled(connected);
        refresh->setEnabled(!selected.isEmpty() && !build.isEmpty() && (connected || phase==Closed));
        arm->setEnabled(valid);
        arm->setText(multi?"启动所选":"开始采集");
        probe->setEnabled(valid);
        duplicate->setEnabled(connected && !group.nextTag().isEmpty());
        stop->setEnabled(phase==Active || phase==Arming || phase==Validating || (phase==Measuring && autoStart));
        stop->setText(multi?"全部卸载":"卸载断点");
        stopOne->setVisible(multi);
        stopOne->setEnabled(phase==Active && t.running && !t.stopping);
        every->setEnabled(connected);
        list->setEnabled(navigating());
        remove->setEnabled(!selected.isEmpty() && !busy() && phase!=Measuring);
        pause->setEnabled(t.frozen.has_value() || (t.running && t.history.received()));
        const auto n=group.tracks.size();
        right->setTabText(1,(busy()?QString("● "):QString())+
            (n?QString("采集点 %1").arg(selected):QString("采集点")));
        bottom->setTabText(1,multi?QString("多点事件   %1 / %2").arg(group.running()).arg(n):
            busy()?"● 单点事件":"单点事件");
        updateList();
    }

    void openConditionalCapture() {
        if (phase!=Active) {
            message("请先启动至少一个采集点，再布置条件录制。");
            return;
        }
        QStringList tags;
        for (const auto &[tag,t]:group.tracks)
            if (t.running && !t.capture.isEmpty()) tags.append(tag);
        if (tags.isEmpty()) {
            message("当前采集点没有可用的局部变量，请先勾选变量并重新启动采集。");
            return;
        }
        QDialog dialog(settings);
        dialog.setObjectName("pointConditionalDialog");
        dialog.setWindowTitle("条件录制 · 实时 PointJson");
        dialog.resize(520,360);
        auto *outer=new QVBoxLayout(&dialog);
        auto *form=new QFormLayout;
        auto *point=new QComboBox(&dialog);
        point->addItems(tags);
        auto *field=new QComboBox(&dialog);
        auto *comparison=new QComboBox(&dialog);
        comparison->addItem("高于",int(CaptureComparator::Above));
        comparison->addItem("低于",int(CaptureComparator::Below));
        comparison->addItem("上穿",int(CaptureComparator::CrossAbove));
        comparison->addItem("下穿",int(CaptureComparator::CrossBelow));
        comparison->addItem("等于",int(CaptureComparator::Equal));
        auto *threshold=new QDoubleSpinBox(&dialog);
        threshold->setRange(-1.0e15,1.0e15);
        threshold->setDecimals(9);
        auto *pre=new QSpinBox(&dialog);
        auto *post=new QSpinBox(&dialog);
        auto *cooldown=new QSpinBox(&dialog);
        for (auto *spin:{pre,post,cooldown}) {
            spin->setRange(0,600000);
            spin->setSuffix(" ms");
        }
        pre->setValue(100);post->setValue(200);
        auto *repeat=new QCheckBox("重复捕获",&dialog);
        form->addRow("采集点",point);
        form->addRow("变量",field);
        form->addRow("比较",comparison);
        form->addRow("阈值",threshold);
        form->addRow("前窗",pre);
        form->addRow("后窗",post);
        form->addRow("冷却",cooldown);
        form->addRow({},repeat);
        outer->addLayout(form);
        auto *hint=new QLabel(&dialog);
        hint->setWordWrap(true);
        outer->addWidget(hint);
        auto *buttons=new QHBoxLayout;
        auto *ok=new QPushButton("开始",&dialog);
        auto *cancel=new QPushButton("取消",&dialog);
        buttons->addStretch();buttons->addWidget(ok);buttons->addWidget(cancel);
        outer->addLayout(buttons);
        auto fill=[&] {
            field->clear();
            const auto it=group.tracks.find(point->currentText());
            if (it==group.tracks.end()) return;
            for (int i=0;i<it->second.capture.size();++i) {
                const auto &f=it->second.capture.at(i);
                field->addItem(f.name+" · "+f.type,i);
            }
        };
        auto updateHint=[&] {
            const auto it=group.tracks.find(point->currentText());
            hint->setText(it!=group.tracks.end() && it->second.conditionDevice
                ?"当前采集器支持设备侧缓存，将优先在设备上布防。缺值不会当作零，条件段写入当前 EWREC。"
                :"条件判断在已到达的 PointJson 上执行。缺值不会当作零，结果写入当前 EWREC。");
        };
        fill();
        updateHint();
        connect(point,&QComboBox::currentTextChanged,&dialog,[&]{fill();updateHint();});
        connect(cancel,&QPushButton::clicked,&dialog,&QDialog::reject);
        connect(ok,&QPushButton::clicked,&dialog,[&] {
            if (field->currentIndex()<0) return;
            dialog.accept();
        });
        if (dialog.exec()!=QDialog::Accepted) return;
        const auto it=group.tracks.find(point->currentText());
        if (it==group.tracks.end() || field->currentIndex()<0) return message("条件变量已失效，请重新选择采集点。");
        ConditionalPointRule rule;
        rule.tag=point->currentText();
        rule.fieldIndex=field->currentData().toInt();
        rule.capture.comparator=static_cast<CaptureComparator>(comparison->currentData().toInt());
        rule.capture.threshold=threshold->value();
        rule.capture.preWindowNs=quint64(pre->value())*1000000ULL;
        rule.capture.postWindowNs=quint64(post->value())*1000000ULL;
        rule.capture.cooldownNs=quint64(cooldown->value())*1000000ULL;
        rule.capture.repeat=repeat->isChecked();
        rule.capture.historyCapacity=65536;
        QString error;
        if (it->second.conditionDevice) {
            if (!channel || !host->conditionalDeviceStart ||
                !host->conditionalDeviceStart(rule,error)) {
                message("设备条件录制未启动 · "+(error.isEmpty()?QString("设备条件能力不可用"):error));
                return;
            }
            pendingDeviceRule=rule;
            deviceConditionPending=true;
            channel->send(deviceConditionCommand(rule));
            conditional->setText("正在设备布防…");
            message(QString("正在设备侧布防 · %1.%2 · 等待采集器确认")
                .arg(rule.tag).arg(it->second.capture.at(rule.fieldIndex).name));
            controls();
            return;
        }
        if (!host->conditionalStart || !host->conditionalStart(rule,error)) {
            message("条件录制未启动 · "+(error.isEmpty()?QString("请先开始全量录制"):error));
            return;
        }
        conditionalActive=true;
        conditional->setText("停止条件录制");
        message(QString("条件录制已启动 · %1.%2 · 前窗 %3 ms · 后窗 %4 ms")
            .arg(rule.tag).arg(it->second.capture.at(rule.fieldIndex).name)
            .arg(pre->value()).arg(post->value()));
        controls();
    }
    void stopConditionalCapture(const QString &reason) {
        if (deviceConditionPending || deviceConditionalActive) {
            const auto tag=deviceConditionPending?pendingDeviceRule.tag:activeDeviceRule.tag;
            if (channel && phase==Active && !deviceConditionStopPending &&
                (reason=="用户停止" || reason=="采集点已卸载" ||
                 reason=="设备条件回执无效" || reason=="条件段写盘失败")) {
                channel->send(deviceConditionOff(tag));
                deviceConditionStopPending=true;
                controls();
                return;
            }
            QString error;
            const bool ok=!host->conditionalDeviceStop ||
                host->conditionalDeviceStop(reason,error);
            deviceConditionPending=false;
            deviceConditionalActive=false;
            deviceConditionStopPending=false;
            pendingDeviceRule={};
            activeDeviceRule={};
            conditionalActive=false;
            conditional->setText("条件录制…");
            if (reason=="用户停止")
                message(ok?"条件录制已停止":("条件录制停止失败 · "+error));
            controls();
            return;
        }
        if (!conditionalActive) return;
        QString error;
        const bool ok=!host->conditionalStop || host->conditionalStop(reason,error);
        conditionalActive=false;
        conditional->setText("条件录制…");
        if (reason=="用户停止")
            message(ok?"条件录制已停止":("条件录制停止失败 · "+error));
        controls();
    }
    void edited() {
        auto issue=group.validate(false);
        QList<FrameLane> lanes;
        if (issue.isEmpty()) issue=frames->resolve(lanes);
        message(issue.isEmpty()?QString("已选 %1 个点   ·   %2 个线程，可检测槽位或开始采集。")
            .arg(enabledCount()).arg(group.demand().size()):issue);
        controls();
    }
    int enabledCount() const {
        int count=0;
        for (const auto &[key,t]:group.tracks) if (t.enabled) ++count;
        return count;
    }
    void clearMarkers() {
        markers[0]=markers[1]=0;
        current=0;
        endUs=0;
        table->clearSelection();
        table->scrollToTop();
    }
    void bindView() {
        auto &t=currentTrack();
        binding=true;
        const QSignalBlocker b1(pause),b2(view);
        mark->setText(selected.isEmpty()?"◆":"◆ "+selected);
        title->setText(selected.isEmpty()?"尚未设置采集点":location(t.source));
        title->setToolTip(Qt::convertFromPlainText(t.source.path));
        address->setText(selected.isEmpty()?QString("Perf  ·  硬件执行断点"):
            QString("%1 %2    文件偏移 %3").arg(t.pc?"运行 PC":"链接",hex(t.pc?t.pc:t.source.pc),hex(t.source.offset)));
        address->setToolTip(address->text());
        operation->setText(t.source.instruction);
        operation->setToolTip(t.source.instruction);
        watch->setVisible(!selected.isEmpty());
        watch->setFields(t.fields,t.note);
        watch->restoreSelection(t.chosen);
        threads->setCurrentIndex(t.tid?threads->findData(t.tid):-1);
        every->setValue(t.every);
        clearMarkers();
        drawnLast=0;
        markers[0]=t.markers[0];markers[1]=t.markers[1];
        current=t.cursor;
        endUs=t.viewEnd;
        capture=t.capture;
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
        scope->setData({},span->currentData().toInt());
        view->setVisible(!capture.isEmpty());
        view->setCurrentIndex(capture.isEmpty()?0:1);
        charts->setCurrentIndex(view->currentIndex());
        stacked->setVisible(!capture.isEmpty());
        pause->setChecked(t.frozen.has_value());
        pause->setText(t.frozen?"继续显示":"暂停显示");
        binding=false;
        controls();
        draw();
        if (eventAt(markers[current]))
            table->selectRow(int(displayed().events().back().ordinal-markers[current]));
    }
    void dropFrames() {
        group.frames.reset();
        frames->reset();
        pendingLanes.clear();
        linkedPoint.clear();
        missingFrame=false;
    }
    void releaseFrame() {
        if (linkedPoint.isEmpty()) return;
        auto *track=group.find(linkedPoint);
        linkedPoint.clear();
        missingFrame=false;
        if (!track) return;
        track->frozen.reset();
        track->markers[0]=track->markers[1]=0;
        if (track==&currentTrack()) {
            clearMarkers();
            pause->setChecked(false);
            draw();
            message(group.running()?"正在采集，已恢复实时显示。":"已回到该点的最新记录。");
        }
    }
    void showFrame(const QString &tag,quint64 ordinal) {
        auto *t=group.find(tag);
        if (!t) return;
        if (tag!=linkedPoint) releaseFrame();
        if (t->frozen && (!ordinal || t->frozen->events().empty() ||
            ordinal<t->frozen->events().front().ordinal || ordinal>t->frozen->events().back().ordinal))
            t->frozen.reset();
        missingFrame=!ordinal;
        linkedPoint=tag;
        selected=tag;
        right->setCurrentIndex(1);
        t->markers[0]=t->markers[1]=0;
        bindView();
        syncMarks();
        source->revealPoint(t->source);
        if (ordinal && eventAt(ordinal)) {
            selectMarker(ordinal,0);
            message(QString("帧关联   ·   %1    历史快照 #%2    ·    %3 ns")
                        .arg(tag).arg(ordinal).arg(eventAt(ordinal)->ns));
        } else {
            message("该点缺测或存在多个候选，未选择历史快照。");
        }
    }
    void focus(const QString &key,bool navigate) {
        if (!group.find(key)) return;
        if (!linkedPoint.isEmpty() && key!=linkedPoint) releaseFrame();
        if (key!=selected) {
            selected=key;
            bindView();
        }
        syncMarks();
        auto &t=currentTrack();
        if (navigate) source->revealPoint(t.source);
        if (!t.error.isEmpty()) message(t.error);
        else if (phase==Ready) edited();
    }
    void reset() {
        retire();
        group={};
        lastConfig.clear();
        lastFrameConfig.clear();
        conditionalActive=false;
        deviceConditionPending=false;
        deviceConditionalActive=false;
        deviceConditionStopPending=false;
        pendingDeviceRule={};
        activeDeviceRule={};
        spoolCursor=0;
        spoolSession.clear();
        spoolHasMore=false;
        spoolAutoPage=false;
        spoolPageCount=0;
        liveSpoolSegments.clear();
        scheduledSpoolDiscover=false;
        dropFrames();
        selected.clear();
        pendingQueries.clear();
        {const QSignalBlocker guard(threads);threads->clear();}
        status(Closed,"点源码行的菱形添加采集点。相同指令可用「复制到线程」。");
        bindView();
    }
    void removePoint() {
        if (busy() || selected.isEmpty()) return;
        if (group.tracks.size()==1) return reset();
        releaseFrame();
        dropFrames();
        group.tracks.erase(selected);
        selected=group.tracks.begin()->first;
        group.budget.clear();
        syncMarks();
        bindView();
        source->revealPoint(currentTrack().source);
        if (phase!=Ready && !build.isEmpty()) loadThreads();
        else if (phase==Ready) edited();
    }
    void copyPoint() {
        const auto key=group.nextTag();
        if (phase!=Ready || key.isEmpty()) return;
        const auto &from=currentTrack();
        auto &t=group.tracks[key];
        t.source=from.source;
        t.fields=from.fields;
        t.chosen=from.chosen;
        t.note=from.note;
        t.catalogued=from.catalogued;
        t.every=from.every;
        focus(key,true);
        message("请选择执行同一条指令的另一个线程。");
    }
    void select(const SourcePoint &p) {
        if (busy() || phase==Measuring) return;
        releaseFrame();
        for (auto *tab:{right,bottom}) {
            tab->setCurrentIndex(1);
            if (auto *dock=qobject_cast<QDockWidget*>(tab->parentWidget())) {
                dock->show();dock->raise();
            }
        }
        if (!group.tracks.empty() && build.isEmpty()) return;
        for (const auto &[key,t]:group.tracks) if (t.source==p) {
            focus(currentTrack().source==p?selected:key,false);
            if (phase==Closed) loadThreads();
            return;
        }
        const auto key=group.nextTag();
        if (key.isEmpty()) {
            syncMarks();
            return message("最多配置 16 个采集点，请先移除一个点。");
        }
        auto &t=group.tracks[key];
        t.source=p;
        t.note="正在解析指令位置…";
        selected=key;
        syncMarks();
        bindView();
        loadThreads();
    }
    void loadThreads() {
        if (selected.isEmpty() || busy()) return;
        if (build.isEmpty()) return status(Closed,"请重新连接目标进程。");
        group.budget.clear();
        if (phase==Ready && channel) {
            status(Loading,"正在刷新线程…");
            channel->send("LIST");
            return;
        }
        retire();
        for (auto &[key,t]:group.tracks) t.catalogued=false;
        SshConfig cfg;
        if (!host->configure || !host->configure(cfg))
            return status(Closed,"无法确认目标身份，请重新连接进程。");
        channel=std::make_shared<Channel>();
        status(Loading,"正在核对映像并获取线程…");
        const auto transport=host->transport;
        worker=QThread::create([c=channel,cfg=std::move(cfg),transport]() mutable {
            c->run(std::move(cfg),transport);
        });
        worker->start();
    }
    QString invalidSource() const {
        for (const auto &[tag,t]:group.tracks) if (t.enabled && !source->canArm(t.source))
            return QString("采集点 %1 的源码映射已失效，请重新选择该指令。").arg(tag);
        return {};
    }
    void confirm() {
        if (phase!=Ready || !channel || !group.validate(false).isEmpty()) return;
        if (const auto why=invalidSource();!why.isEmpty()) return message(why);
        if (const auto why=frames->resolve(pendingLanes);!why.isEmpty()) return message(why);
        const auto expected=channel;
        const auto plan=group.command(build);
        if (host->rawConfig) {
            QJsonArray sites;
            for (const auto &[tag,t]:group.tracks) if (t.enabled) {
                sites.append(QJsonObject{{"tag",tag},{"path",t.source.path},
                    {"line",t.source.line},{"instruction",t.source.instruction},
                    {"pc",QString::number(t.source.pc)},{"offset",QString::number(t.source.offset)},
                    {"tid",t.tid},{"thread",t.thread},{"start",t.start},{"every",t.every}});
            }
            const QJsonObject config{{"type","point-config"},
                                     {"buildId",build},
                                     {"command",QString::fromLatin1(plan)},
                                     {"sites",sites}};
            lastConfig=QJsonDocument(config).toJson(QJsonDocument::Compact);
            host->rawConfig(lastConfig);
        }
        QStringList details;
        for (const auto &[key,t]:group.tracks) if (t.enabled) {
            QStringList names;
            for (const auto &f:t.chosen) names.append(f.name);
            details.append(QString("%1   %2   %3   %4\n%5   ·   每 %6 次   ·   %7%8")
                .arg(key,location(t.source),hex(t.source.pc),t.source.instruction,t.thread)
                .arg(t.every).arg(names.isEmpty()?"仅事件":names.join("、"),
                     t.source.verified?"":"   ·   源码版本未验证"));
        }
        QMessageBox dialog(QMessageBox::Question,"启用硬件执行断点",{},
                           QMessageBox::Yes|QMessageBox::Cancel,settings);
        dialog.setObjectName("pointConfirm");
        dialog.setTextFormat(Qt::PlainText);
        dialog.setDefaultButton(QMessageBox::Cancel);
        QString line=QString("%1\n%2 个采集点   ·   %3 个线程\n").arg(identity).arg(details.size()).arg(group.demand().size());
        if (details.size()<=4) line+="\n"+details.join("\n\n");
        else {
            line+="\n请展开详细信息核对每个位置、线程和字段。";
            dialog.setDetailedText(details.join("\n\n"));
        }
        if (frames->configured()) line+="\n\n"+frames->description();
        dialog.setText(line+"\n\n先检测每个线程的执行槽位，再依次启用整组。每点占用所属线程 1 个槽位。"
                       "\n在指令执行前触发，每次命中均有额外开销。只传回事件和勾选的变量值。"
                       "\n成功启动会清空所选点的旧记录，挂载失败会释放本组断点。");
        if (dialog.exec()!=QMessageBox::Yes || phase!=Ready || channel!=expected || plan!=group.command(build)) return;
        measure(true);
    }
    void measure(bool start) {
        if (phase!=Ready || !channel || !group.validate(false).isEmpty()) return;
        queuedStop=false;
        autoStart=start;
        group.budget.clear();
        pendingQueries.clear();
        QSet<int> tids;
        for (const auto &[tag,t]:group.tracks) if (t.enabled && !tids.contains(t.tid)) {
            tids.insert(t.tid);
            pendingQueries.append(tag);
        }
        status(Measuring,"正在分线程检测可用执行槽位…");
        queryNext();
    }
    void queryNext() {
        deadline.restart();
        if (!pendingQueries.isEmpty()) {
            const auto &t=group.tracks.at(pendingQueries.front());
            if (phase==Measuring)
                channel->send("SLOTS "+build.toLatin1()+' '+QByteArray::number(t.tid)+' '+
                              t.start.toLatin1()+' '+QByteArray::number(t.source.offset));
            else channel->send("LOCALS "+build.toLatin1()+' '+QByteArray::number(t.source.offset));
            return;
        }
        if (phase==LoadingLocals) {
            status(Ready,threads->count()?"请选择线程和变量。点击另一源码行可添加新点。":"未发现可用线程。");
            bindView();
            return;
        }
        if (phase==Measuring) {
            const auto why=group.validate(true);
            if (!why.isEmpty()) return status(Ready,why);
            if (!autoStart) {
                QStringList parts;
                const auto need=group.demand();
                for(auto i=need.cbegin();i!=need.cend();++i) {
                    const auto cap=group.budget.value(i.key());
                    parts.append(QString("TID %1   %2 / %3%4").arg(i.key()).arg(i.value())
                        .arg(cap.capped?"≥":"").arg(cap.available));
                }
                return status(Ready,"槽位需求 / 可用   ·   "+parts.join("     "));
            }
            QSet<quint64> seen;
            for (const auto &[tag,t]:group.tracks)
                if (t.enabled && !t.chosen.isEmpty() && !seen.contains(t.source.offset)) {
                    seen.insert(t.source.offset);
                    pendingQueries.append(tag);
                }
            status(Validating,"正在核对各指令的变量位置…");
            return queryNext();
        }
        if (const auto why=invalidSource();!why.isEmpty()) return status(Ready,why);
        status(Arming,"正在挂载整组断点…");
        channel->send(group.command(build));
    }
    bool conditionAckMatches(const QJsonObject &obj,const ConditionalPointRule &rule,
                             QString &error) const {
        const auto &capture=rule.capture;
        bool thresholdOk=false;
        const auto threshold=obj.value("threshold").toString().toDouble(&thresholdOk);
        auto readNs=[&](const char *key,quint64 expected) {
            bool ok=false;
            const auto text=obj.value(key).toString();
            const auto value=text.toULongLong(&ok);
            return ok && !text.isEmpty() && QString::number(value)==text && value==expected;
        };
        bool capacityOk=false;
        const auto capacity=obj.value("historyCapacity").toVariant().toULongLong(&capacityOk);
        const bool matches=obj.value("tag").toString()==rule.tag &&
            obj.value("fieldIndex").toInt(-1)==rule.fieldIndex &&
            obj.value("comparator").toInt(0)==int(capture.comparator) && thresholdOk &&
            threshold==capture.threshold && readNs("preWindowNs",capture.preWindowNs) &&
            readNs("postWindowNs",capture.postWindowNs) &&
            readNs("cooldownNs",capture.cooldownNs) &&
            obj.value("repeat").isBool() && obj.value("repeat").toBool()==capture.repeat &&
            capacityOk && capacity==quint64(capture.historyCapacity);
        if (!matches) error="设备条件布防回执与请求不一致";
        return matches;
    }
    void disarmOne() {
        auto &t=currentTrack();
        if (phase!=Active || !t.running || t.stopping || !channel) return;
        if ((deviceConditionPending && pendingDeviceRule.tag==selected) ||
            (deviceConditionalActive && activeDeviceRule.tag==selected))
            stopConditionalCapture("采集点已卸载");
        channel->send("DISARM "+selected.toLatin1());
        t.stopping=true;
        t.stopRequest.start();
        message("正在卸载采集点 "+selected);
        controls();
    }
    void disarm() {
        stopConditionalCapture("采集点已卸载");
        if (!busy() || !channel || phase==Disarming) return;
        if (phase==Validating || phase==Measuring) {
            queuedStop=true;
            message("正在取消启动…");
            return;
        }
        if (phase==Arming) {queuedStop=true;return;}
        status(Disarming,"正在卸载并核对各点最终计数…");
        channel->send("DISARM");
    }
    void failed(QString reason) {
        stopConditionalCapture("设备事件通道中断");
        const bool pending=busy();
        retire();
        group.interrupt(reason);
        frames->refresh(true);
        pendingQueries.clear();
        group.budget.clear();
        status(Closed,reason.left(200)+(pending?"  ·  采集中断，未收到完整终态":""));
        draw();
    }
    void receiveThreads(const QJsonObject &obj) {
        if (obj["buildId"].toString()!=build || !obj["threads"].isArray())
            return failed("运行映像不匹配，请重新选择进程。");
        const QSignalBlocker guard(threads);
        threads->clear();
        const auto entries=obj["threads"].toArray();
        if (entries.size()>8192) return failed("线程目录过大");
        QSet<int> known;
        for (const auto &item:entries) {
            const auto t=item.toObject();
            const int id=t["tid"].toInt();
            const auto ticks=t["start"].toString();
            if (id<=0 || known.contains(id) || !ticks.toULongLong() || QString::number(ticks.toULongLong())!=ticks)
                return failed("线程身份无效");
            known.insert(id);
            const auto name=t["name"].toString().simplified().left(64);
            threads->addItem(QString("%1   ·   TID %2").arg(name).arg(id),id);
            threads->setItemData(threads->count()-1,ticks,Qt::UserRole+1);
        }
        pendingQueries.clear();
        for (auto &[key,t]:group.tracks) {
            int index=threads->findData(t.tid);
            if (index>=0 && threads->itemData(index,Qt::UserRole+1).toString()!=t.start) index=-1;
            if (!t.tid && !t.catalogued && entries.size()==1) index=0;
            if (index<0) {
                t.tid=0;t.start.clear();t.thread.clear();
            } else {
                t.tid=threads->itemData(index).toInt();
                t.thread=threads->itemText(index);
                t.start=threads->itemData(index,Qt::UserRole+1).toString();
            }
            if (!t.catalogued) pendingQueries.append(key);
        }
        status(LoadingLocals,"正在解析所选指令的局部变量…");
        queryNext();
    }
    void receiveCatalog(const QJsonObject &obj) {
        if (pendingQueries.isEmpty()) return failed("意外的变量目录");
        auto &t=group.tracks.at(pendingQueries.takeFirst());
        if (obj["buildId"].toString()!=build || obj["offset"].toString()!=QString::number(t.source.offset))
            return failed("变量目录与所选指令不匹配，请重新选择采集点。");
        QString note;
        QList<PointField> fields;
        if (!parsePointFields(obj,fields,note)) return failed("局部变量目录无效，已关闭采集点通道。");
        if (phase==Validating) {
            for(const auto &[tag,v]:group.tracks)
                if (v.enabled && v.source.offset==t.source.offset && !v.chosen.isEmpty() && v.fields!=fields) {
                    group.budget.clear();
                    for (auto &[k,item]:group.tracks) if (item.source.offset==t.source.offset) {
                        item.chosen.clear(); item.fields=fields; item.note=note;
                    }
                    pendingQueries.clear();
                    status(Ready,"采集点 "+tag+" 的变量位置已变化，请重新选择字段。");
                    return bindView();
                }
        } else {
            if (fields!=t.fields) t.chosen.clear();
            t.fields=fields;t.note=note;t.catalogued=true;
        }
        queryNext();
    }
    void accept(const QByteArray &frame) {
        const auto obj=QJsonDocument::fromJson(frame).object();
        const auto type=obj["type"].toString();
        if (type=="condition-spool-discover") {
            const auto sessions=obj["sessions"];
            if (!sessions.isArray()) {
                message("设备条件 spool 会话发现响应无效");
                return;
            }
            int valid=0;
            QStringList nonces,labels;
            for (const auto &value:sessions.toArray()) {
                if (!value.isObject()) {
                    message("设备条件 spool 会话记录格式无效");
                    return;
                }
                const auto session=value.toObject();
                quint64 bytes=0,modifiedNs=0;
                const auto nonce=session["sessionNonce"].toString();
                if (nonce.isEmpty() || !jsonU64(session["bytes"],bytes) ||
                    !jsonU64(session["modifiedNs"],modifiedNs) ||
                    (session.contains("hasRecords") && !session["hasRecords"].isBool())) {
                    message("设备条件 spool 会话身份或时间无效");
                    return;
                }
                ++valid;
                nonces.append(nonce);
                const auto state=session.contains("hasRecords")?
                    (session["hasRecords"].toBool()?QStringLiteral("有记录"):QStringLiteral("空 session")):
                    QStringLiteral("记录数未知");
                labels.append(QString("%1   ·   %2   ·   文件 %3 B")
                    .arg(nonce,state).arg(bytes));
            }
            message(QString("设备条件 spool 发现 %1 个历史会话，可用完整 session nonce 取回").arg(valid));
            if (nonces.isEmpty()) return;
            bool accepted=false;
            const auto label=QInputDialog::getItem(settings,"取回历史条件段",
                "选择 session nonce",labels,0,false,&accepted);
            const auto index=labels.indexOf(label);
            const auto nonce=index>=0?nonces.at(index):QString();
            if (accepted && !nonce.isEmpty()) {
                spoolAutoPage=true;
                spoolPageCount=0;
                host->requestConditionSpoolGetSession(nonce,0,64,256*1024);
                message("正在取回历史设备条件段 · "+nonce);
            }
            return;
        }
        if (type=="condition-spool-list" || type=="condition-spool-get") {
            const bool includePayload=type=="condition-spool-get";
            const bool hasSession=obj.contains("sessionNonce");
            const auto sessionNonce=obj["sessionNonce"].toString();
            const bool historical=includePayload && hasSession && !sessionNonce.isEmpty();
            if (historical && phase!=Ready) {
                spoolAutoPage=false;
                spoolHasMore=false;
                message("历史设备条件段返回时采集点已进入活动状态，已丢弃该页");
                controls();
                return;
            }
            if (hasSession && (sessionNonce.isEmpty() || sessionNonce.size()>128)) {
                message("设备条件 spool session nonce 无效");
                return;
            }
            if (historical && sessionNonce!=spoolSession) {
                spoolSession=sessionNonce;
                spoolCursor=0;
                liveSpoolSegments.clear();
            } else if (!historical && !spoolSession.isEmpty()) {
                spoolSession.clear();
                spoolCursor=0;
            }
            quint64 nextOrdinal=0;
            const auto recordsValue=obj["records"];
            if (!recordsValue.isArray() || !obj["hasMore"].isBool() ||
                !jsonU64(obj["nextOrdinal"],nextOrdinal)) {
                message("设备条件 spool 分页响应无效");
                return;
            }
            spoolHasMore=obj["hasMore"].toBool();
            quint64 dropped=0;
            if (obj.contains("dropped") && !jsonU64(obj["dropped"],dropped)) {
                message("设备条件 spool 丢弃计数无效");
                return;
            }
            quint64 previous=0;
            const quint64 cursorBefore=spoolCursor;
            int accepted=0;
            int alreadyRecorded=0;
            for (const auto &value:recordsValue.toArray()) {
                if (!value.isObject()) {
                    message("设备条件 spool 记录格式无效");
                    return;
                }
                const auto record=value.toObject();
                quint64 ordinal=0,timestampNs=0;
                const int bytes=record["bytes"].toInt(-1);
                if (!jsonU64(record["ordinal"],ordinal) || !ordinal ||
                    !jsonU64(record["timestampNs"],timestampNs) || !timestampNs ||
                    ordinal<=previous || bytes<0 ||
                    (nextOrdinal && ordinal>nextOrdinal)) {
                    message("设备条件 spool 记录序号或时间无效");
                    return;
                }
                previous=ordinal;
                if (!includePayload) continue;
                if (!record["payload"].isString()) {
                    message("设备条件 spool 载荷格式无效");
                    return;
                }
                const auto payload=record["payload"].toString().toUtf8();
                if (payload.size()!=bytes) {
                    message("设备条件 spool 载荷长度校验失败");
                    return;
                }
                QJsonParseError parseError;
                const auto segment=QJsonDocument::fromJson(payload,&parseError);
                if (segment.isNull() || !segment.isObject() ||
                    segment.object()["type"].toString()!="condition-segment" ||
                    segment.object()["version"].toInt()!=1) {
                    message("设备条件 spool 内层条件段无效");
                    return;
                }
                quint64 triggerNs=0;
                if (!jsonU64(segment.object()["triggerNs"],triggerNs) || !triggerNs) {
                    message("设备条件 spool 条件段时间无效");
                    return;
                }
                if (ordinal<=spoolCursor) continue;
                if (liveSpoolSegments.take(payload)) {
                    spoolCursor=ordinal;
                    ++alreadyRecorded;
                    continue;
                }
                const auto &sink=historical?host->conditionalRecoveredSegment:host->conditionalSegment;
                if (!sink) {
                    spoolAutoPage=false;
                    message("当前录制没有条件段写入回调");
                    return;
                }
                QString error;
                if (!sink(payload,triggerNs,error)) {
                    spoolAutoPage=false;
                    message("设备条件 spool 段未写入 · "+
                        (error.isEmpty()?QString("格式或录制状态无效"):error));
                    return;
                }
                liveSpoolSegments.remember(payload);
                spoolCursor=ordinal;
                ++accepted;
            }
            bool continueHistorical=false;
            if (includePayload) {
                const auto suffix=obj["hasMore"].toBool()?
                    QString("，可从序号 %1 继续").arg(nextOrdinal):QString();
                const auto reused=alreadyRecorded?
                    QString("，其中 %1 段已由实时通道写入").arg(alreadyRecorded):QString();
                const auto loss=dropped?
                    QString("，设备累计丢弃 %1 段").arg(dropped):QString();
                const auto origin=historical?QString("，来源历史会话 %1").arg(sessionNonce):QString();
                message(QString("设备条件 spool 已处理 %1 段%2%3%4%5")
                    .arg(accepted+alreadyRecorded).arg(reused).arg(loss).arg(suffix).arg(origin));
                if (historical && !spoolHasMore) spoolAutoPage=false;
                if (historical && spoolAutoPage && spoolHasMore) {
                    if (phase!=Ready || !channel || !host->conditionalRecoveredSegment ||
                        spoolCursor<=cursorBefore || spoolPageCount>=maxAutoSpoolPages) {
                        spoolAutoPage=false;
                        message("历史设备条件段分页未安全前进，已停止自动取回，请检查设备 spool。");
                    } else {
                        continueHistorical=true;
                    }
                }
            } else {
                const auto loss=dropped?
                    QString("，设备累计丢弃 %1 段").arg(dropped):QString();
                message(QString("设备条件 spool 保留 %1 条记录%2")
                    .arg(recordsValue.toArray().size())
                    .arg((obj["hasMore"].toBool()?QString("，下一页序号 %1").arg(nextOrdinal):QString())+loss));
            }
            controls();
            if (continueHistorical) {
                ++spoolPageCount;
                host->requestConditionSpoolGetSession(sessionNonce,spoolCursor,64,256*1024);
                message(QString("正在继续取回历史设备条件段 · 从序号 %1 开始").arg(spoolCursor+1));
            }
            return;
        }
        if (type=="condition-spool-rejected") {
            spoolAutoPage=false;
            spoolHasMore=false;
            message("设备条件 spool 请求失败 · "+
                obj["message"].toString("设备拒绝了条件 spool 请求"));
            controls();
            return;
        }
        if (type=="condition-spool-cleared") {
            spoolCursor=0;
            spoolSession.clear();
            spoolHasMore=false;
            spoolAutoPage=false;
            spoolPageCount=0;
            message("设备条件 spool 已清空");
            controls();
            return;
        }
        if (type=="condition-segment") {
            QString error;
            quint64 triggerNs=0;
            if (liveSpoolSegments.take(frame)) return;
            bool ok=false;
            triggerNs=obj["triggerNs"].toString().toULongLong(&ok);
            if (!ok || !triggerNs || !host->conditionalSegment ||
                !host->conditionalSegment(frame,triggerNs,error)) {
                if (deviceConditionPending || deviceConditionalActive)
                    stopConditionalCapture("条件段写盘失败");
                message("设备条件段未写入 · "+(error.isEmpty()?QString("格式或录制状态无效"):error));
            } else {
                liveSpoolSegments.remember(frame);
            }
            return;
        }
        if (type=="condition-armed") {
            if (!deviceConditionPending) {
                message("收到未请求的设备条件布防回执");
                return;
            }
            QString error;
            if (!conditionAckMatches(obj,pendingDeviceRule,error) ||
                !host->conditionalDeviceArmed ||
                !host->conditionalDeviceArmed(pendingDeviceRule,error)) {
                stopConditionalCapture("设备条件回执无效");
                message(error.isEmpty()?QString("设备条件布防回执无效"):error);
                return;
            }
            activeDeviceRule=pendingDeviceRule;
            pendingDeviceRule={};
            deviceConditionPending=false;
            deviceConditionalActive=true;
            conditionalActive=true;
            conditional->setText("停止条件录制");
            message(QString("设备条件录制已启动 · %1").arg(activeDeviceRule.tag));
            controls();
            return;
        }
        if (type=="condition-rejected" || type=="condition-failed") {
            const auto messageText=obj["message"].toString("设备条件采集失败");
            if (deviceConditionPending || deviceConditionalActive)
                stopConditionalCapture("设备条件采集失败");
            message(messageText);
            return;
        }
        if (type=="condition-disarmed") {
            if (deviceConditionPending || deviceConditionalActive) {
                const auto expectedTag=deviceConditionPending?pendingDeviceRule.tag:activeDeviceRule.tag;
                if (obj.value("tag").toString()!=expectedTag) {
                    message("设备条件停止回执与当前规则不一致");
                    return;
                }
                QString error;
                if (host->conditionalDeviceStop)
                    host->conditionalDeviceStop("设备条件已停止",error);
                deviceConditionPending=false;
                deviceConditionalActive=false;
                pendingDeviceRule={};
                activeDeviceRule={};
                conditionalActive=false;
                controls();
            }
            return;
        }
        quint64 deviceNs=0;
        const auto events=obj["events"].toArray();
        if (!events.isEmpty()) {
            const auto row=events.first().toArray();
            bool ok=false;
            if (!row.isEmpty()) {
                deviceNs=row.at(0).toString().toULongLong(&ok);
                if (!ok) deviceNs=0;
            }
        }
        if (host->rawEvent) host->rawEvent(frame,deviceNs);
        if (conditionalActive && type=="events" && host->conditionalIngest) {
            QString error;
            if (!host->conditionalIngest(frame,error)) {
                stopConditionalCapture("条件事件无效或写盘失败");
                message("条件录制已停止 · "+(error.isEmpty()?QString("事件或写盘失败"):error));
            }
        }
        if (type=="idle") return;
        if (type=="error") return failed(obj["message"].toString("设备不支持该采集请求"));
        if (type=="threads" && phase==Loading) return receiveThreads(obj);
        if (queuedStop && (phase==Measuring || phase==Validating)) {
            pendingQueries.clear();
            return status(Ready,"启动已取消，未挂载断点。");
        }
        if (type=="rejected" && (phase==Arming || phase==Measuring)) {
            const QString tag=obj["tag"].toString();
            group.interrupt({});
            return status(Ready,(tag.isEmpty()?QString():"采集点 "+tag+"   ·   ")+
                obj["message"].toString("无法分配执行断点").left(240)+"   ·   本组未启动");
        }
        if (type=="slots" && phase==Measuring && !pendingQueries.isEmpty()) {
            const auto &t=group.tracks.at(pendingQueries.takeFirst());
            const auto cap=obj["available"].toInt(-1);
            if (obj["tid"].toInt()!=t.tid || cap<0 || cap>PointGroup::limit || !obj["capped"].isBool())
                return failed("槽位检测响应无效");
            group.budget[t.tid]={cap,obj["capped"].toBool()};
            return queryNext();
        }
        if (type=="locals" && (phase==LoadingLocals || phase==Validating)) return receiveCatalog(obj);
        if (type=="armed" && phase==Arming) {
            if (!group.acknowledge(obj)) failed("设备挂载的位置、线程或变量顺序与申请不一致");
            return;
        }
        if (type=="started" && phase==Arming) {
            if (!group.begin(obj["count"].toInt(),pendingLanes)) return failed("采集点未全部就绪，已停止采集。");
            linkedPoint.clear();
            missingFrame=false;
            frames->started();
            const bool switched=!currentTrack().enabled;
            if (switched)
                for (const auto &[tag,t]:group.tracks) if (t.running) {selected=tag;break;}
            status(Active,QString("● 正在采集   ·   %1 个点   ·   %2 个线程").arg(group.running()).arg(group.demand().size()));
            bindView();
            if (!group.frames.lanes().empty()) bottom->setCurrentWidget(frames);
            if (switched) source->revealPoint(currentTrack().source);
            if (queuedStop) disarm();
            return;
        }
        if (phase==Active || phase==Disarming) {
            if (type=="ended" && !group.running()) {
                int errors=0;
                quint64 hits=0,received=0,missing=0;
                for (const auto &[tag,t]:group.tracks) if (t.enabled) {
                    if (!t.error.isEmpty()) ++errors;
                    hits+=t.history.hits();
                    received+=t.history.received();
                    missing+=t.history.missing();
                }
                status(Ready,errors?QString("已结束，%1 个点中断，详情见各点状态。").arg(errors):
                    QString("断点已卸载   ·   本轮命中 %1   ·   实收 %2   ·   缺失 %3")
                    .arg(hits).arg(received).arg(missing));
                frames->refresh(true);
                return draw();
            }
            const auto tag=obj["tag"].toString();
            if (!group.ingest(obj)) return failed("事件标识、数据或计数无效，已关闭采集通道");
            if (type=="done" || type=="failed") {
                const auto &t=group.tracks.at(tag);
                message("采集点 "+tag+(t.error.isEmpty()?" 已卸载":" 中断   ·   "+t.error));
                syncMarks();
                controls();
            }
            dirty=true;
            return;
        }
        failed("未知或乱序的事件响应，请重连目标。");
    }
    const PointHistory &displayed() const {return currentTrack().displayed();}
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
    void selectMarker(quint64 ordinal,int index) {
        if (!eventAt(ordinal)) return;
        if (!currentTrack().frozen && currentTrack().running) pause->setChecked(true);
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
        selectMarker(model->index(row,0).data().toULongLong(),0);
    }
    void selectTime(qint64 t,int index) {
        const auto &rows=displayed().events();
        if (rows.empty() || t<timeUs(rows.front()) || t>timeUs(rows.back())) return;
        auto nearest=std::lower_bound(rows.cbegin(),rows.cend(),t,
            [this](const auto &e,qint64 wanted){return timeUs(e)<wanted;});
        if (nearest!=rows.cbegin() && t-timeUs(*(nearest-1))<=timeUs(*nearest)-t) --nearest;
        selectMarker(nearest->ordinal,index);
    }

    void plotSnapshot() {
        if (missingFrame) {
            watch->clearValues();
            cursor->setProperty("ordinal",0);
            scope->setProperty("ordinal",0);
            cursor->setText("本帧无唯一命中");
            scope->setData({},span->currentData().toInt());
            drawnLast=0;
            return;
        }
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
        auto &t=currentTrack();
        auto &sinceRows=t.sinceRows;
        const auto &frozen=t.frozen;
        const auto &log=displayed();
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
        const QString speed=!frozen && t.running && sinceRows.isValid() && sinceRows.elapsed()>1500?
            QString("暂无新事件"):QString("%1 条/s").arg(rate,0,'f',1);
        outputTitle->setText(!selected.isEmpty()?QString("◆ %5    %1    ·    %2    ·    %3    ·    %4")
            .arg(location(t.source),t.recordedThread.isEmpty()?"未开始":t.recordedThread,
                 frozen?"显示已暂停":t.running?"实时":log.finished()?"历史":log.received()?"中断 · 历史":"未采集",speed,selected):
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
        model->show(selected,log,t.recordedTid,fieldNames);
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
        t.markers[0]=markers[0];t.markers[1]=markers[1];
        t.cursor=current;t.viewEnd=endUs;
        dirty=false;
    }
    void drain() {
        if(!channel) return;
        QList<QByteArray> incoming;
        QString result;
        {
            QMutexLocker lock(&channel->mutex);
            incoming.swap(channel->frames);
            channel->bytes=0;
            result=channel->result;
        }
        for(const auto &f:incoming) {
            accept(f);
            if(!channel) return;
        }
        if(!result.isEmpty()) return failed(result);
        if(!navigating() && deadline.elapsed()>25000)
            return failed("事件请求超时，已关闭观察通道");
        if (phase==Active) for (const auto &[tag,t]:group.tracks)
            if (t.stopping && t.stopRequest.elapsed()>25000)
                return failed("未收到采集点 "+tag+" 的卸载回执，已关闭观察通道");
        const bool changed=dirty;
        if (dirty) {
            controls();
            if (currentTrack().frozen) dirty=false;
            else if (output->isVisible() || watch->isVisible() || !busy()) draw();
        }
        frames->refresh(false,changed);
    }
};

PointPanel::PointPanel(SourceView *source,QTabWidget *right,QTabWidget *bottom)
    : d(std::make_unique<Impl>(this,source,right,bottom)) {}
PointPanel::~PointPanel()=default;
bool PointPanel::busy() const {return d->busy();}
void PointPanel::stop() {d->disarm();}
void PointPanel::emitRecordingConfig() {
    if (!d->lastConfig.isEmpty() && d->host->rawConfig) d->host->rawConfig(d->lastConfig);
    if (!d->lastFrameConfig.isEmpty() && d->host->rawConfig) d->host->rawConfig(d->lastFrameConfig);
}
void PointPanel::stopConditional(const QString &reason) { d->stopConditionalCapture(reason); }
void PointPanel::requestConditionSpoolList() {
    d->requestSpool("CONDITION-SPOOL LIST");
}
void PointPanel::requestConditionSpoolGet(quint64 afterOrdinal,int limit,int maxBytes) {
    if (limit<1 || limit>256 || maxBytes<1 || maxBytes>512*1024) {
        d->message("条件 spool 分页参数超出允许范围");
        return;
    }
    d->requestSpool("CONDITION-SPOOL GET "+QByteArray::number(afterOrdinal)+' '+
                    QByteArray::number(limit)+' '+QByteArray::number(maxBytes));
}
void PointPanel::requestConditionSpoolDiscover() {
    d->requestSpool("CONDITION-SPOOL DISCOVER");
}
void PointPanel::scheduleConditionSpoolDiscover() {
    d->scheduledSpoolDiscover=true;
    if (d->phase==Impl::Ready && d->channel) {
        d->scheduledSpoolDiscover=false;
        d->requestSpool("CONDITION-SPOOL DISCOVER");
        d->message("正在自动发现重连前的条件 spool 历史会话…");
    }
}
void PointPanel::requestConditionSpoolGetSession(const QString &sessionNonce,
                                                 quint64 afterOrdinal,int limit,int maxBytes) {
    if (sessionNonce.isEmpty() || sessionNonce.size()>128 ||
        std::any_of(sessionNonce.cbegin(),sessionNonce.cend(),[](QChar c) {
            return !(c.isLetterOrNumber() || c==QLatin1Char('.') ||
                     c==QLatin1Char('_') || c==QLatin1Char('-'));
        }) || limit<1 || limit>256 || maxBytes<1 || maxBytes>512*1024) {
        d->message("条件 spool 历史会话或分页参数无效");
        return;
    }
    const bool newSession=d->spoolSession!=sessionNonce;
    d->spoolSession=sessionNonce;
    d->spoolCursor=afterOrdinal;
    d->spoolHasMore=false;
    if (newSession) d->liveSpoolSegments.clear();
    d->controls();
    d->requestSpool("CONDITION-SPOOL GET-SESSION "+sessionNonce.toLatin1()+' '+
                    QByteArray::number(afterOrdinal)+' '+QByteArray::number(limit)+' '+
                    QByteArray::number(maxBytes));
}
void PointPanel::clearConditionSpool() {
    d->requestSpool("CONDITION-SPOOL CLEAR");
}
void PointPanel::setTarget(QString id,QString name) {
    d->stopConditionalCapture("目标进程已切换");
    d->build=std::move(id);
    d->identity=std::move(name);
    d->reset();
}
void PointPanel::disconnectTarget() {
    d->build.clear();
    d->spoolCursor=0;
    d->spoolSession.clear();
    d->spoolHasMore=false;
    d->spoolAutoPage=false;
    d->spoolPageCount=0;
    d->liveSpoolSegments.clear();
    if (d->channel || !d->group.tracks.empty()) d->failed("原设备连接结束，保留历史。请重新选择进程。");
}
} // namespace monitor
