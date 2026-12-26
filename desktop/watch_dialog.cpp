#include "session.h"
#include "watch_chart.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMutexLocker>
#include <QPointer>
#include <QPushButton>
#include <QScreen>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace monitor {
namespace {

QLabel *textLabel(const QString &text, const char *id) {
    auto *label = new QLabel(text);
    label->setTextFormat(Qt::PlainText);
    label->setObjectName(id);
    return label;
}

// Never reuse a subscription across a reconnect, PID reuse or image change.
// The normal telemetry worker neither parses nor queues Watch samples.
class WatchDialog final : public QDialog {
    QPointer<Session> session_;
    const QString connection_;
    const ProcessKey process_;
    QThread *worker_ = nullptr;
    QTimer refresh_;
    QMutex mutex_;
    QByteArray next_;
    QList<QByteArray> inbox_;
    qsizetype queuedBytes_ = 0;
    QString stage_, transportError_;

    QTreeWidget *tree_ = new QTreeWidget;
    QLineEdit *filter_ = new QLineEdit;
    QCheckBox *checkedOnly_ = new QCheckBox("仅已选");
    QComboBox *period_ = new QComboBox, *span_ = new QComboBox;
    QPushButton *pause_ = new QPushButton("暂停显示"), *clear_ = new QPushButton("清空波形");
    WatchChart *chart_ = new WatchChart;
    QLabel *status_ = textLabel("正在连接…","watchStatus");
    QLabel *count_ = textLabel("变量目录","section"), *limit_ = textLabel({},"muted");
    QLabel *legend_ = new QLabel;
    QList<QTreeWidgetItem*> selected_;
    QList<WatchTrace> traces_;
    QStringList readings_;
    quint32 revision_ = 0, receivedRevision_ = 0;
    qint64 last_ = 0;
    int breaks_ = 0;
    bool finished_ = false, dirty_ = true;

    void setup(const QString &device,const Process &target) {
        setObjectName("watchDialog");
        setAttribute(Qt::WA_DeleteOnClose);
        setWindowFlag(Qt::WindowMinMaxButtonsHint);
        setWindowTitle("EmbWave  ·  变量波形  —  "+target.name);
        resize(QSize(1130,680).boundedTo(screen()->availableSize()-QSize(30,50)));
        auto *layout=new QVBoxLayout(this);
        layout->setContentsMargins(14,12,14,10);
        layout->setSpacing(10);
        auto *bar=new QHBoxLayout;
        layout->addLayout(bar);
        auto *heading=textLabel(target.name,"heading");
        heading->setToolTip(target.name);
        heading->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        bar->addWidget(heading,1);
        auto *identity=textLabel(QString("%1   /   PID %2").arg(device).arg(target.pid),"muted");
        identity->setMaximumWidth(215);
        identity->setToolTip(identity->text());
        bar->addWidget(identity);
        bar->addSpacing(14);
        period_->setObjectName("watchPeriod");
        for (int ms : {10,20,50,100,200,500,1000})
            period_->addItem(QString("%1 ms").arg(ms),ms);
        period_->setCurrentIndex(1);
        span_->setObjectName("watchSpan");
        for (int sec : {1,2,5,10,30,60}) span_->addItem(QString("%1 秒").arg(sec),sec*1000);
        span_->setCurrentIndex(2);
        auto *stacked=new QCheckBox("分轨");
        stacked->setObjectName("watchStacked");
        stacked->setChecked(true);
        stacked->setToolTip("取消勾选以共用纵轴叠加曲线");
        pause_->setObjectName("watchPause");
        pause_->setCheckable(true);
        pause_->setToolTip("暂停画面，后台继续采集。恢复后回到实时位置。");
        clear_->setObjectName("watchClear");
        for (auto *button : {pause_,clear_}) button->setAutoDefault(false);
        bar->addWidget(textLabel("周期","muted"));
        bar->addWidget(period_);
        bar->addSpacing(6);
        bar->addWidget(textLabel("时窗","muted"));
        bar->addWidget(span_);
        bar->addWidget(stacked);
        bar->addWidget(pause_);
        bar->addWidget(clear_);
        auto *split=new QSplitter;
        split->setChildrenCollapsible(false);
        layout->addWidget(split,1);
        auto *left=new QWidget;
        auto *list=new QVBoxLayout(left);
        list->setContentsMargins(0,0,5,0);
        auto *title=new QHBoxLayout;
        title->addWidget(count_);
        title->addStretch();
        title->addWidget(checkedOnly_);
        list->addLayout(title);
        filter_->setObjectName("watchFilter");
        filter_->setPlaceholderText("搜索变量名或类型");
        filter_->setClearButtonEnabled(true);
        list->addWidget(filter_);
        tree_->setObjectName("watchVariables");
        tree_->setUniformRowHeights(true);
        tree_->setRootIsDecorated(false);
        tree_->setHeaderLabels({"变量","类型","当前值"});
        tree_->setStyleSheet("QTreeView::item { min-height: 26px; padding: 1px; }");
        tree_->header()->setMinimumSectionSize(55);
        tree_->setColumnWidth(0,175);
        tree_->setColumnWidth(1,87);
        tree_->header()->setStretchLastSection(false);
        tree_->header()->setSectionResizeMode(2,QHeaderView::Stretch);
        tree_->setMinimumWidth(260);
        list->addWidget(tree_,1);
        limit_->setWordWrap(true);
        limit_->hide();
        list->addWidget(limit_);
        split->addWidget(left);

        auto *right=new QFrame;
        right->setObjectName("panel");
        auto *plot=new QVBoxLayout(right);
        plot->setContentsMargins(8,7,8,5);
        legend_->setTextFormat(Qt::RichText);
        legend_->setWordWrap(true);
        legend_->setMinimumHeight(24);
        legend_->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        plot->addWidget(legend_);
        plot->addWidget(chart_,1);
        split->addWidget(right);
        split->setStretchFactor(1,1);
        split->setSizes({412,680});
        auto *footer=new QHBoxLayout;
        status_->setWordWrap(true);
        status_->setTextInteractionFlags(Qt::TextSelectableByMouse);
        footer->addWidget(status_,1);
        footer->addWidget(textLabel("只读   ·   设备单调时钟","muted"));
        layout->addLayout(footer);
        connect(tree_, &QTreeWidget::itemChanged,this,[this](QTreeWidgetItem *row,int column){
            if (!column && !finished_) toggle(row);
        });
        connect(filter_,&QLineEdit::textChanged,this,[this]{filterRows();});
        connect(checkedOnly_,&QCheckBox::toggled,this,[this]{filterRows();});
        connect(stacked,&QCheckBox::toggled,chart_,&WatchChart::setStacked);
        connect(period_,&QComboBox::currentIndexChanged,this,[this]{subscribe();});
        connect(span_,&QComboBox::currentIndexChanged,this,[this]{replot();});
        connect(pause_,&QPushButton::toggled,this,[this](bool paused){
            if (finished_) {
                pause_->setEnabled(false);
                span_->setEnabled(true);
                replot();
                return;
            }
            pause_->setText(paused?"恢复显示":"暂停显示");
            tree_->setEnabled(!paused);
            clear_->setEnabled(!paused);
            period_->setEnabled(!paused);
            span_->setEnabled(!paused);
            if (paused) status_->setText("已暂停显示  ·  后台仍在采集");
            else replot();
        });
        connect(clear_,&QPushButton::clicked,this,[this]{
            for (auto &line:traces_) line.points.clear();
            breaks_=0;
            last_=0;
            replot();
        });
        pause_->setEnabled(false);
        clear_->setEnabled(false);
        replot();
    }

    void filterRows() {
        const auto query=filter_->text().trimmed();
        for (int i=0;i<tree_->topLevelItemCount();++i) {
            auto *row=tree_->topLevelItem(i);
            const bool match=row->text(0).contains(query,Qt::CaseInsensitive) ||
                             row->text(1).contains(query,Qt::CaseInsensitive);
            row->setHidden(!match || (checkedOnly_->isChecked() && row->checkState(0)!=Qt::Checked));
        }
    }

    void toggle(QTreeWidgetItem *row) {
        const QSignalBlocker guard(tree_);
        const int index=int(selected_.indexOf(row));
        if (row->checkState(0)==Qt::Checked && index<0) {
            if (selected_.size()==8) {
                row->setCheckState(0,Qt::Unchecked);
                limit_->setText("已选满 8 路。请先取消一项。");
                limit_->show();
                return;
            }
            static const std::array<QColor,8> colors{QColor("#46a7ff"),QColor("#13c9ae"),QColor("#f6ae45"),
                  QColor("#b089ff"),QColor("#fa738a"),QColor("#89c650"),QColor("#52cced"),QColor("#e17bda")};
            const auto color=*std::find_if(colors.begin(),colors.end(),[this](const QColor &c){
                return std::none_of(traces_.cbegin(),traces_.cend(),[&](const auto &t){return t.color==c;});
            });
            selected_.append(row);
            traces_.append({row->text(0),color,{}});
            readings_.append("—");
        } else if (row->checkState(0)!=Qt::Checked && index>=0) {
            selected_.removeAt(index);
            traces_.removeAt(index);
            readings_.removeAt(index);
            row->setText(2,"—");
            row->setToolTip(2,{});
            row->setForeground(0,{});
            limit_->setText(limit_->property("note").toString());
            limit_->setVisible(!limit_->text().isEmpty());
        } else return;
        if (checkedOnly_->isChecked()) filterRows();
        subscribe();
    }

    void subscribe() {
        if (finished_ || !tree_->topLevelItemCount()) return;
        QByteArray cmd="SET "+QByteArray::number(++revision_)+' '+QByteArray::number(period_->currentData().toInt());
        for (const auto *row : std::as_const(selected_)) cmd+=' '+QByteArray::number(row->data(0,Qt::UserRole).toInt());
        if (selected_.isEmpty()) { last_=0; breaks_=0; }
        {
            QMutexLocker lock(&mutex_);
            next_=cmd+'\n';
        }
        replot();
    }

    void replot() {
        const QSignalBlocker guard(tree_);
        const bool light=palette().window().color().lightness()>128;
        QStringList legend;
        int samples=0;
        const int ms=span_->currentData().toInt();
        for (int i=0;i<traces_.size();++i) {
            const auto &line=traces_.at(i);
            const auto ink=light?line.color.darker(140):line.color;
            auto *row=selected_.at(i);
            row->setForeground(0,ink);
            row->setText(2,readings_.at(i));
            row->setToolTip(2,readings_.at(i));
            const auto name=fontMetrics().elidedText(line.name,Qt::ElideMiddle,160).toHtmlEscaped();
            legend.append(QString("<span style=\"color:%1\">●&nbsp; %2</span>").arg(ink.name(),name));
            const auto first=std::lower_bound(line.points.cbegin(),line.points.cend(),last_-ms*1000LL,
                                               [](const auto &point,qint64 t){return point.us<t;});
            const auto count=std::count_if(first,line.points.cend(),[](const auto &point){
                return std::isfinite(point.value);
            });
            samples=std::max(samples,int(count));
        }
        const auto title=legend.empty() ? QString("实时波形") : legend.join("&nbsp;&nbsp;&nbsp;&nbsp; ");
        if (title!=legend_->text()) legend_->setText(title);
        chart_->setData(traces_,ms);
        chart_->setProperty("samples",samples);
        chart_->setProperty("channels",int(traces_.size()));
        chart_->setProperty("lastUs",last_);
        dirty_=false;
        if (finished_ || !tree_->topLevelItemCount()) return;
        count_->setText(QString("变量  %1    ·    已选 %2 / 8").arg(tree_->topLevelItemCount()).arg(selected_.size()));
        const bool active=!selected_.isEmpty();
        pause_->setEnabled(active);
        clear_->setEnabled(active);
        status_->setText(active ?
            QString("实时采集    ·    %1 路    ·    目标 %2 Hz    ·    窗内 %3 点    ·    间断 %4 次")
            .arg(selected_.size()).arg(1000/period_->currentData().toInt()).arg(samples).arg(breaks_) :
            QStringLiteral("已读取 DWARF 目录，勾选变量开始采样"));
    }

    bool catalog(const QJsonObject &obj) {
        const auto vars=obj["variables"].toArray();
        if (tree_->topLevelItemCount() || vars.empty() || vars.size()>4096) return false;
        const QSignalBlocker guard(tree_);
        for (const auto &v : vars) {
            const auto var=v.toObject();
            const auto name=var["name"].toString(), type=var["type"].toString();
            if (name.isEmpty() || name.size()>256 || type.isEmpty() || type.size()>128) return false;
            const int id=tree_->topLevelItemCount();
            auto *row=new QTreeWidgetItem(tree_,{name,type,"—"});
            row->setData(0,Qt::UserRole,id);
            row->setData(1,Qt::UserRole,var["integer"].toBool());
            row->setCheckState(0,Qt::Unchecked);
            row->setToolTip(0,name);
            row->setToolTip(1,type);
        }
        tree_->sortItems(0,Qt::AscendingOrder);
        limit_->setText(obj["note"].toString().left(300));
        limit_->setProperty("note",limit_->text());
        limit_->setVisible(!limit_->text().isEmpty());
        filterRows();
        dirty_=true;
        return true;
    }

    bool acceptFrame(const QByteArray &payload) {
        const auto obj=QJsonDocument::fromJson(payload).object();
        const auto kind=obj["type"].toString();
        if (kind=="error") {
            finish(obj["message"].toString().left(400));
            return true;
        }
        if (kind=="catalog") return catalog(obj);
        if (kind=="idle") return true;
        if (kind!="sample" || !revision_) return false;
        const auto rev=obj["rev"].toInteger();
        if (rev<=0 || rev>revision_) return false;
        if (rev<revision_) return true; // Old response while SET is in flight.
        const auto us=obj["us"].toInteger();
        const auto data=obj["values"].toArray();
        if (us<=last_ || us>INT64_MAX/2 || data.isEmpty() || data.size()!=traces_.size()) return false;
        std::array<double,8> numbers{};
        for (int i=0;i<data.size();++i) {
            const auto s=data.at(i).toString();
            if (s.isEmpty() || s.size()>48) return false;
            bool ok=false;
            numbers[i]=s.toDouble(&ok);
            if (!ok && s!="nan" && s!="-nan" && s!="inf" && s!="-inf") return false;
            if (!ok || !std::isfinite(numbers[i])) numbers[i]=missingReading;
        }
        const bool gap=last_ && receivedRevision_==revision_ &&
                       us-last_>period_->currentData().toInt()*1800LL;
        receivedRevision_=revision_;
        if (gap) ++breaks_;
        for (int i=0;i<data.size();++i) {
            readings_[i]=data.at(i).toString();
            auto &points=traces_[i].points;
            if (gap && !points.empty()) points.append({last_+1,missingReading});
            const bool integral=selected_.at(i)->data(1,Qt::UserRole).toBool();
            points.append({us,numbers[i],integral ? readings_.at(i) : QString{}});
            while (points.size()>12002 || points.first().us<us-60000000LL) points.removeFirst();
        }
        last_=us;
        dirty_=true;
        return true;
    }

    void finish(const QString &message) {
        if (finished_) return;
        finished_=true;
        refresh_.stop();
        worker_->requestInterruption();
        if (pause_->isChecked()) pause_->setText("查看末帧");
        else pause_->setEnabled(false);
        clear_->setEnabled(false);
        period_->setEnabled(false);
        tree_->setEnabled(false);
        if (!pause_->isChecked()) replot();
        status_->setText("已停止    ·    "+message);
    }

    void drain() {
        if (finished_) return;
        if (!session_ || !session_->device().online || !session_->canSetInterval() ||
            session_->device().sessionId!=connection_) {
            finish("设备会话已结束。重新连接后请重新选择进程。");
            return;
        }
        QList<QByteArray> frames;
        QString stage, error;
        {
            QMutexLocker lock(&mutex_);
            frames.swap(inbox_);
            queuedBytes_=0;
            stage.swap(stage_);
            error.swap(transportError_);
        }
        if (!stage.isEmpty() && !tree_->topLevelItemCount()) status_->setText(stage+"…");
        for (const auto &bytes:std::as_const(frames)) {
            if (!acceptFrame(bytes)) { finish("变量数据格式异常"); return; }
            if (finished_) return;
        }
        if (!error.isEmpty()) finish(error);
        else if (dirty_ && !pause_->isChecked()) replot();
    }

    void run(SshConfig &config) {
        SshCallbacks cb;
        cb.cancelled=[] {return QThread::currentThread()->isInterruptionRequested();};
        cb.stage=[this](QString text){QMutexLocker lock(&mutex_);stage_=std::move(text);};
        cb.pathUpdate=[this]{QMutexLocker lock(&mutex_);return std::exchange(next_,{});};
        cb.frame=[this](QByteArray data,QString){
            QMutexLocker lock(&mutex_);
            if (inbox_.size()>=512 || queuedBytes_+data.size()>12*1024*1024) {
                transportError_="接收队列已满，请降低采样频率";
                return false;
            }
            queuedBytes_+=data.size();
            inbox_.append(std::move(data));
            return true;
        };
        const auto result=runSsh(config,cb);
        config.password.fill(0);
        config.password.clear();
        QMutexLocker lock(&mutex_);
        if (transportError_.isEmpty()) transportError_=result.message.isEmpty() ?
            QStringLiteral("观察通道已关闭") : result.message;
    }

public:
    WatchDialog(QWidget *parent,Session *owner,const Process &target,SshConfig config)
        :QDialog(parent),session_(owner),connection_(owner->device().sessionId),process_(target.key()) {
        setup(owner->profile().label(),target);
        config.watchPid=target.pid;
        config.watchStart=target.started;
        config.watchBoot=target.bootId;
        config.password.detach();
        worker_=QThread::create([this,config=std::move(config)]() mutable {run(config);});
        connect(&refresh_,&QTimer::timeout,this,[this]{drain();});
        refresh_.start(33);
        worker_->start();
    }
    ~WatchDialog() override {
        worker_->requestInterruption();
        worker_->wait();
        delete worker_;
    }
    bool matches(Session *s,const ProcessKey &key) const {
        return !finished_ && session_==s && connection_==s->device().sessionId && process_==key;
    }
};

} // namespace

void Session::openWatch(QWidget *parent,const Process &target) {
    const auto key=target.key();
    const auto &d=device();
    if (!d.online || !canSetInterval() || d.bootId.isEmpty() || config_.fingerprint.isEmpty() ||
        std::none_of(d.processes.cbegin(),d.processes.cend(),[&](const Process &p){
            return !p.exited && !p.uncertain && p.key()==key;
        })) {
        QMessageBox::information(parent,"变量波形","无法确认进程实例。请检查设备连接、启动标识，并选择当前正在运行的进程。");
        return;
    }
    for (auto *dialog:parent->findChildren<QDialog*>("watchDialog")) {
        auto *watch=dynamic_cast<WatchDialog*>(dialog);
        if (watch && watch->isVisible() && watch->matches(this,key)) {
            if (watch->isMinimized()) watch->showNormal();
            watch->raise();
            watch->activateWindow();
            return;
        }
    }
    (new WatchDialog(parent,this,target,config_))->show();
}

} // namespace monitor
