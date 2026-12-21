#include "overview_details.h"
#include <QComboBox>
#include <QGridLayout>
#include <QHelpEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QProgressBar>
#include <QSignalBlocker>
#include <QStyledItemDelegate>
#include <QToolTip>

namespace monitor {
using namespace overview;
namespace {
QString capacity(double used, double total) {
    if (!std::isfinite(used) || !std::isfinite(total) || total <= 0) return "—";
    const auto size = [](double v) {
        if (v > 0 && v < 0.001) return QStringLiteral("<0.001");
        return v < 0.1 ? QString::number(v,'g',2) : v == std::floor(v) ? QString::number(v) : num(v);
    };
    return size(used) + " / " + size(total) + " GB";
}

// Paint comparison bars only when the complete numeric value fits alongside.
class Meter final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    void paint(QPainter *p, const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        auto opt = option;
        initStyleOption(&opt, index);
        const double ratio = index.data(Qt::UserRole).toDouble();
        const auto text = opt.text;
        const int left = std::max(index.column()==2 ? 60 : 111, opt.fontMetrics.horizontalAdvance(text)+15);
        if (!std::isfinite(ratio) || left+40>opt.rect.width()) {
            QStyledItemDelegate::paint(p, option, index);
            return;
        }
        opt.text.clear();
        opt.widget->style()->drawControl(QStyle::CE_ItemViewItem, &opt, p, opt.widget);
        p->save();
        p->setFont(opt.font);
        p->setPen(opt.palette.text().color());
        p->drawText(opt.rect.adjusted(6,0,0,0), Qt::AlignVCenter|Qt::AlignLeft, text);
        QRect bar(opt.rect.left()+left,opt.rect.center().y()-3,opt.rect.width()-left-10,7);
        p->fillRect(bar,opt.palette.mid());
        bar.setWidth(qRound(bar.width()*std::clamp(ratio,0.,1.)));
        p->fillRect(bar,index.column()==2 ? blue : violet);
        p->restore();
    }
};

class HostInfo final : public QLabel {
    QString full;
public:
    HostInfo() {
        setObjectName("muted");
        setTextFormat(Qt::PlainText);
        setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    }
    void setInfo(const QString &info) {
        full=info;
        setToolTip(tip(info));
        setText(fontMetrics().elidedText(full,Qt::ElideRight,width()));
    }
    void resizeEvent(QResizeEvent *e) override {
        QLabel::resizeEvent(e);
        setText(fontMetrics().elidedText(full,Qt::ElideRight,width()));
    }
};

class Peaks final : public QWidget {
public:
    QVector<double> cores, current;
    QStringList names;
    bool online = false;
    Peaks() { setMinimumSize(250,114); setMouseTracking(true); }
    bool event(QEvent *e) override {
        if (e->type()==QEvent::ToolTip && !cores.isEmpty()) {
            auto *help = static_cast<QHelpEvent *>(e);
            const int i = int(std::floor((help->pos().x()-47.)*cores.size()/(width()-59.)));
            if (i>=0 && i<cores.size() && help->pos().y()>32) {
                QToolTip::showText(help->globalPos(),tip(names.value(i)+"    当前 "+
                    percent(current.value(i,missingReading))+"    峰值 "+percent(cores[i])),this);
                return true;
            }
        }
        return QWidget::event(e);
    }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const bool light = palette().color(QPalette::Window).lightness()>128;
        const QColor axis(light ? "#c8d4df" : "#334458");
        p.setPen(axis);
        p.setBrush(palette().base());
        p.drawRoundedRect(QRectF(rect()).adjusted(.5,.5,-.5,-.5),4,4);
        auto f = font();
        f.setPixelSize(14);
        f.setBold(true);
        p.setFont(f);
        p.setPen(palette().color(QPalette::Text));
        p.drawText(12,22,"各核心峰值 · 60 秒  ›");
        if (cores.isEmpty()) {
            p.drawText(rect(),Qt::AlignCenter,online ? "暂无核心数据" : "离线");
            return;
        }
        f.setBold(false);
        f.setPixelSize(12);
        p.setFont(f);
        const int h=height()-76;
        const int base=height()-27;
        const int divisions=h<70 ? 2 : 4;
        for (int i=0; i<=divisions; ++i) {
            p.setPen(axis);
            const int y=base-h*i/divisions;
            p.drawLine(47,y,width()-12,y);
            p.setPen(palette().color(QPalette::Text));
            p.drawText(4,y-10,38,20,Qt::AlignRight|Qt::AlignVCenter,QString::number(i*100/divisions)+"%");
        }
        const qreal dx=(width()-59.)/cores.size();
        const int stride=std::max(1, int(std::ceil(26./dx)));
        for (int i=0; i<cores.size(); ++i) {
            const qreal x=47+i*dx;
            if (i % stride == 0)
                p.drawText(QRectF(x+dx/2-16,base+3,32,20),Qt::AlignCenter,names.value(i).mid(3));
            if (!std::isfinite(cores[i])) {
                if (dx>29) p.drawText(QRectF(x,base-20,dx,17),Qt::AlignCenter,"—");
                continue;
            }
            const qreal y=base-h*std::clamp(cores[i],0.,100.)/100.;
            const auto color=cores[i]>95 ? amber : blue;
            p.fillRect(QRectF(x+dx*.13,y,dx*.74,base-y),light ? color.darker(112):color);
            if (dx>29) p.drawText(QRectF(x,y-18,dx,17),Qt::AlignCenter,dx>43 ? num(cores[i])+"%" : QString::number(qRound(cores[i])));
        }
    }
};

struct VolumeRow {
    QLabel *mount;
    QProgressBar *used;
    QLabel *amount;
};
} // namespace

struct OverviewPage::Impl : QObject {
    Snapshot snapshot;
    int current=-1;
    QTableWidget *fleet=table("fleet",{"设备","架构","CPU","内存","接收 RX","发送 TX","进程","运行时间","状态 / 接收时间"});
    QTableWidget *hot=table("leaders",{"进程名","PID","CPU","内存"});
    Trend *cpu=new Trend, *memory=new Trend, *network=new Trend;
    Peaks *peaks=new Peaks;
    QLabel *online=caption({},"live"), *title=caption({},"section");
    HostInfo *info=new HostInfo;
    QComboBox *interfaceBox=new QComboBox, *unit=new QComboBox;
    QPushButton *detailsButton=new QPushButton("指标详情"), *mountsButton=new QPushButton;
    QGridLayout *volumes=new QGridLayout;
    QList<VolumeRow> volumeRows;
    Details *details=nullptr;

    explicit Impl(OverviewPage *page) : QObject(page) {
        auto *layout=new QVBoxLayout(page);
        layout->setContentsMargins(0,0,0,0);
        layout->setSpacing(6);
        auto *top=new QHBoxLayout;
        top->addWidget(caption("设备总览","heading"));
        top->addSpacing(8);
        top->addWidget(online);
        top->addStretch();
        top->addWidget(caption("当前设备网卡","muted"));
        interfaceBox->setObjectName("interfaceSelector");
        interfaceBox->setFixedWidth(158);
        unit->setObjectName("rateUnit");
        unit->addItems({"MB/s","Mbit/s"});
        unit->setMinimumWidth(90);
        unit->setToolTip("切换总览网络速率单位，1 MB/s = 8 Mbit/s");
        detailsButton->setObjectName("metricDetails");
        top->addWidget(interfaceBox);
        top->addWidget(unit);
        top->addWidget(detailsButton);
        layout->addLayout(top);
        fleet->setCursor(Qt::PointingHandCursor);
        fleet->horizontalHeader()->setSectionResizeMode(QHeaderView::Fixed);
        fleet->horizontalHeader()->setSectionResizeMode(0,QHeaderView::Stretch);
        fleet->horizontalHeader()->setMinimumSectionSize(40);
        auto *meter=new Meter(fleet);
        for (int col : {2,3}) fleet->setItemDelegateForColumn(col,meter);
        fleet->viewport()->installEventFilter(this);
        layout->addWidget(fleet);
        auto *bar=new QHBoxLayout;
        bar->addWidget(title);
        bar->addSpacing(8);
        bar->addWidget(info,1);
        bar->addWidget(caption("最近 60 秒","muted"));
        layout->addLayout(bar);
        auto *grid=new QGridLayout;
        layout->addLayout(grid,1);
        grid->addWidget(cpu,0,0);
        grid->addWidget(memory,0,1);
        network->setObjectName("liveNetwork");
        grid->addWidget(network,1,0);
        grid->addWidget(peaks,1,1);
        page->installEventFilter(this);
        for (auto *chart : {cpu,memory,network}) chart->installEventFilter(this);
        peaks->installEventFilter(this);
        auto *rank=new QFrame;
        rank->setObjectName("panel");
        grid->addWidget(rank,2,0);
        auto *rankLayout=new QVBoxLayout(rank);
        rankLayout->setContentsMargins(6,3,6,4);
        rankLayout->setSpacing(1);
        auto *row=new QHBoxLayout;
        row->addWidget(caption("CPU 占用最高的进程","section"));
        row->addStretch();
        auto *more=new QPushButton("全部进程  ›");
        more->setObjectName("link");
        row->addWidget(more);
        rankLayout->addLayout(row);
        hot->setCursor(Qt::PointingHandCursor);
        hot->setFixedHeight(111);
        setRows(hot,3);
        for (int col=1; col<4; ++col) {
            hot->horizontalHeader()->setSectionResizeMode(col,QHeaderView::Fixed);
            hot->setColumnWidth(col,col==3 ? 114 : 80);
        }
        rankLayout->addWidget(hot);
        auto *disk=new QFrame;
        disk->setObjectName("panel");
        grid->addWidget(disk,2,1);
        auto *dl=new QVBoxLayout(disk);
        dl->setContentsMargins(9,3,9,4);
        dl->setSpacing(3);
        auto *diskTitle=new QHBoxLayout;
        diskTitle->addWidget(caption("文件系统","section"),1);
        mountsButton->setObjectName("link");
        diskTitle->addWidget(mountsButton);
        dl->addLayout(diskTitle);
        dl->addLayout(volumes);
        dl->addStretch();
        volumes->setColumnStretch(1,1);
        volumes->setHorizontalSpacing(11);
        for (int i=0;i<2;++i) {
            grid->setColumnStretch(i,1);
            grid->setRowStretch(i,1);
        }
        connect(fleet,&QTableWidget::currentCellChanged,page,[page](int row,int,int previous,int){
            if(row>=0 && row!=previous && page->changeDevice) page->changeDevice(row);
        });
        connect(unit,&QComboBox::currentIndexChanged,page,[this,page]{
            if(current>=0) page->refresh(snapshot,current);
        });
        connect(interfaceBox,&QComboBox::currentIndexChanged,page,[this,page](int index){
            if(index>=0 && current>=0 && page->changeInterface)
                page->changeInterface(current,interfaceBox->itemData(index).toString());
        });
        connect(detailsButton,&QPushButton::clicked,page,[this]{openDetails(0);});
        connect(mountsButton,&QPushButton::clicked,page,[this]{openDetails(3);});
        connect(hot,&QTableWidget::cellClicked,page,[this,page](int row,int){
            int pid=hot->item(row,1)->text().toInt();
            if(pid && page->showProcess) page->showProcess(pid);
        });
        connect(more,&QPushButton::clicked,page,[page]{if(page->showProcess) page->showProcess(0);});
    }

    bool eventFilter(QObject *target,QEvent *event) override {
        if (target==fleet->viewport() && event->type()==QEvent::Resize) {
            // Keep all nine columns visible at the minimum window width.
            const int extra=std::clamp(fleet->viewport()->width()-810,0,560);
            const int widths[]{0,66,62,116,99,99,51,93,115};
            const int weights[]{0,6,22,22,7,7,6,5,4};
            for (int i=1;i<fleet->columnCount();++i)
                fleet->setColumnWidth(i,widths[i]+extra*weights[i]/100);
        }
        if (target==parent() && event->type()==QEvent::Hide && details) details->hide();
        if ((target==cpu || target==memory || target==network || target==peaks) &&
            (event->type()==QEvent::MouseMove || event->type()==QEvent::MouseButtonRelease)) {
            auto *mouse=static_cast<QMouseEvent *>(event);
            auto *chart=static_cast<QWidget *>(target);
            const bool link=mouse->position().y()<32 && detailsButton->isEnabled();
            if (link) chart->setCursor(Qt::PointingHandCursor);
            else chart->unsetCursor();
            if (link && event->type()==QEvent::MouseButtonRelease && mouse->button()==Qt::LeftButton)
                openDetails(target==memory ? 0 : target==network ? 2 : 1);
        }
        return false;
    }

    void openDetails(int tab) {
        if (!detailsButton->isEnabled() || current<0) return;
        if (!details) details=new Details(static_cast<QWidget *>(parent()));
        details->refresh(snapshot.devices.at(current),NetworkScale(0,unit->currentText()),tab);
        details->show();
        details->raise();
        details->activateWindow();
    }

    void setInterfaces(const Device &d) {
        const QSignalBlocker block(interfaceBox);
        QStringList names=d.interfaces;
        if (!d.preferredInterface.isEmpty() && !names.contains(d.preferredInterface))
            names.append(d.preferredInterface);
        // Keep the popup and keyboard navigation intact across incoming frames.
        if (interfaceBox->count()!=names.size()+1) {
            interfaceBox->clear();
            interfaceBox->addItem("自动",QString());
            for (const auto &name : names) interfaceBox->addItem(name,name);
        }
        interfaceBox->setItemText(0,d.autoInterface.isEmpty() ? QStringLiteral("自动") : "自动 · "+d.autoInterface);
        for (int i=0;i<names.size();++i) {
            const auto &name=names.at(i);
            interfaceBox->setItemText(i+1,i<d.interfaces.size() ? name : name+" · 不可用");
            interfaceBox->setItemData(i+1,name);
        }
        const int index=names.indexOf(d.preferredInterface)+1;
        if (interfaceBox->currentIndex()!=index) interfaceBox->setCurrentIndex(index);
        interfaceBox->setEnabled(!names.isEmpty());
        interfaceBox->setToolTip(tip(d.name+"  ·  "+shown(d.interfaceName)+"  ·  "+shown(d.ip)));
    }

    void showVolumes(const Device &d) {
        const auto &data=d.volumes;
        mountsButton->setText((d.filesystemsComplete ? QString() : QStringLiteral("部分缺测    ")) +
                              QString("全部 (%1)  ›").arg(data.size()));
        mountsButton->setEnabled(detailsButton->isEnabled());
        const int rows=std::clamp(int(data.size()),1,3);
        while (volumeRows.size()<rows) {
            const int i=int(volumeRows.size());
            VolumeRow row{caption({}, "mountpoint"), new QProgressBar, caption({}, "capacity")};
            row.mount->setMinimumHeight(25);
            row.used->setTextVisible(false);
            row.used->setFixedHeight(9);
            volumes->addWidget(row.mount,i,0);
            volumes->addWidget(row.used,i,1,Qt::AlignVCenter);
            volumes->addWidget(row.amount,i,2);
            volumeRows.append(row);
        }
        for (int i=0; i<volumeRows.size(); ++i) {
            const auto &row=volumeRows.at(i);
            row.mount->setVisible(i<rows);
            row.amount->setVisible(i<rows);
            if (i>=rows || i>=data.size()) {
                row.used->hide();
                row.mount->setText(d.online ? "暂无挂载数据" : "离线");
                row.mount->setToolTip({});
                row.amount->clear();
                continue;
            }
            const auto &fs=data.at(i);
            row.mount->setText(row.mount->fontMetrics().elidedText(fs.mountpoint,Qt::ElideMiddle,140));
            const auto detail=tip(fs.mountpoint+"\n"+(fs.error.isEmpty() ?
                percent(fs.usedPct)+"    可用 "+num(fs.availableGB,3)+" GB" : fs.error));
            row.mount->setToolTip(detail);
            row.used->setToolTip(detail);
            row.amount->setToolTip(detail);
            row.amount->setText(fs.error.isEmpty() ? capacity(fs.usedGB,fs.totalGB) : "不可用");
            row.used->setVisible(std::isfinite(fs.usedPct));
            if (std::isfinite(fs.usedPct)) row.used->setValue(qRound(std::clamp(fs.usedPct,0.,100.)));
        }
    }

    void compare(const Snapshot &s, int selected, const NetworkScale &rates) {
        const QSignalBlocker block(fleet);
        setRows(fleet,int(s.devices.size()));
        fleet->setFixedHeight(30+27*std::clamp(int(s.devices.size()),1,3));
        int count=0;
        for (int i=0;i<s.devices.size();++i) {
            const auto &d=s.devices.at(i);
            const bool known=d.lastSample.isValid();
            count+=int(d.online);
            const QString status=(d.online ? QStringLiteral("在线  ") : QStringLiteral("离线  "))+received(d);
            const QString countText=known ? QString::number(d.processCount) +
                (d.processesComplete || !d.online ? "" : " *") : QStringLiteral("—");
            cells(fleet,i,{d.name,shown(d.arch),percent(d.cpu),capacity(d.memoryGB,d.totalGB),
                rates.rate(d.rx),rates.rate(d.tx),countText,shown(d.uptime),status});
            fleet->item(i,2)->setData(Qt::UserRole,d.cpu/100.);
            fleet->item(i,3)->setData(Qt::UserRole,d.totalGB>0 ? d.memoryGB/d.totalGB : missingReading);
            fleet->item(i,4)->setData(Qt::UserRole,d.rx*rates.factor);
            fleet->item(i,5)->setData(Qt::UserRole,d.tx*rates.factor);
            const auto nic=shown(d.interfaceName)+(d.interfaces.contains(d.interfaceName) ? "" : " · 接口不可用");
            for (int col : {4,5})
                fleet->item(i,col)->setToolTip(tip(nic+"    "+fleet->item(i,col)->text()));
            fleet->item(i,0)->setToolTip(tip(d.name+"\n"+shown(d.hostname)+"  ·  "+shown(d.ip)));
            fleet->item(i,6)->setToolTip(tip(countText+(d.processesComplete ? "" : "  ·  部分进程缺测")));
            fleet->item(i,8)->setToolTip(tip(known ? "最后接收  "+d.lastSample.toString("yyyy-MM-dd HH:mm:ss") : status));
            const bool dark=fleet->palette().window().color().lightness()<128;
            fleet->item(i,8)->setForeground(d.online ? QColor(dark?"#42d796":"#137c51")
                                                    : QColor(dark?"#efb966":"#975307"));
        }
        online->setText(QString("%1 / %2 台在线").arg(count).arg(s.devices.size()));
        if (selected>=0 && fleet->currentRow()!=selected) {
            fleet->selectRow(selected);
            fleet->scrollToItem(fleet->item(selected,0));
        }
    }
};

OverviewPage::OverviewPage(QWidget *p) : QWidget(p), ui_(new Impl(this)) {}

void OverviewPage::refresh(const Snapshot &s,int current) {
    auto &ui=*ui_;
    ui.snapshot=s;
    ui.current=current>=0 && current<s.devices.size() ? current : -1;
    const NetworkScale rates(0,ui.unit->currentText());
    ui.compare(s,ui.current,rates);
    if (ui.current<0) {
        if (ui.details) ui.details->hide();
        return;
    }
    const auto &d=s.devices.at(current);
    ui.setInterfaces(d);
    ui.detailsButton->setEnabled(d.lastSample.isValid());
    if (ui.details && ui.details->isVisible()) {
        if (d.lastSample.isValid()) ui.details->refresh(d,rates);
        else ui.details->hide();
    }
    ui.title->setText(ui.title->fontMetrics().elidedText(d.name,Qt::ElideRight,190) +
        (d.online ? QString() : d.lastSample.isValid() ? "   ·   离线，最后接收 "+received(d) : "   ·   离线"));
    ui.title->setToolTip(tip(d.name));
    QStringList facts;
    if (!d.ip.isEmpty()) facts << d.ip;
    if (!d.os.isEmpty()) facts << d.os;
    if (!d.arch.isEmpty()) facts << d.arch;
    if (d.onlineCpus) facts << QString::number(d.onlineCpus)+" 核";
    if (!d.load.isEmpty()) facts << "负载 "+load(d);
    if (d.lastSample.isValid()) facts << QString::number(d.threadCount)+" 线程";
    if (!d.networkComplete || !d.cpuComplete) facts.prepend("部分指标缺测");
    ui.info->setInfo(facts.join("    ·    "));
    ui.cpu->setData("CPU 使用率  ›",d.online?percent(d.cpu):"—",{{"",blue,d.cpuHistory}},0,100,"%");
    ui.memory->setData("内存  ›",d.online?capacity(d.memoryGB,d.totalGB):"—",
                       {{"",violet,d.memoryHistory}},0,std::isfinite(d.totalGB)?d.totalGB:1,"GB");
    drawLiveNetwork(ui.network,shown(d.interfaceName)+"  吞吐量  ›",&d,&d,false,rates.unit);
    ui.showVolumes(d);
    ui.peaks->online=d.online;
    ui.peaks->cores=d.online?d.corePeaks:QVector<double>{};
    ui.peaks->current=d.coreCurrent;
    ui.peaks->names=d.coreNames;
    ui.peaks->update();
    QList<const Process*> list;
    for(const auto &p:d.processes)
        if(d.online && !p.exited && !p.uncertain && std::isfinite(p.cpu)) list.push_back(&p);
    std::partial_sort(list.begin(),list.begin()+std::min(3,int(list.size())),list.end(),[](auto a,auto b){
        return a->cpu==b->cpu ? a->pid<b->pid : a->cpu>b->cpu;
    });
    for(int i=0;i<3;++i) {
        auto *p=list.value(i);
        if(p) cells(ui.hot,i,{p->name,QString::number(p->pid),num(p->cpu)+"%",num(p->rssMiB)+" MiB"});
        else cells(ui.hot,i,{"—","—","—","—"});
    }
}
} // namespace monitor
