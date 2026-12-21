#include "widgets.h"
#include "network_scale.h"
#include <QGridLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QTableWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

namespace monitor {
namespace {
QString num(double n) {
    return std::isfinite(n) ? QString::number(n, 'f', 1) : QStringLiteral("—");
}
QString percent(double n) {
    return std::isfinite(n) ? num(n) + "%" : QStringLiteral("—");
}
QString capacity(double used, double total) {
    if (!std::isfinite(used) || !std::isfinite(total) || total <= 0) return "—";
    const QString size = total == std::floor(total) ? QString::number(total) : num(total);
    return num(used) + " / " + size + " GB";
}

class Peaks final : public QWidget {
public:
    QVector<double> cores;
    bool online = false;
    Peaks() { setMinimumSize(250,114); }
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
        p.drawText(12,22,"各核心峰值（最近 60 秒）");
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
                p.drawText(QRectF(x+dx/2-16,base+3,32,20),Qt::AlignCenter,QString::number(i));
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

QTableWidget *table(const QStringList &headers) {
    auto *t = new QTableWidget(0,int(headers.size()));
    t->setHorizontalHeaderLabels(headers);
    t->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    t->verticalHeader()->hide();
    t->verticalHeader()->setMinimumSectionSize(20);
    t->verticalHeader()->setDefaultSectionSize(27);
    t->setShowGrid(false);
    t->setEditTriggers(QAbstractItemView::NoEditTriggers);
    t->setSelectionBehavior(QAbstractItemView::SelectRows);
    t->setSelectionMode(QAbstractItemView::SingleSelection);
    t->setFixedHeight(111);
    t->setCursor(Qt::PointingHandCursor);
    t->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    return t;
}
void setRows(QTableWidget *t, int count) {
    const int old = t->rowCount();
    if (old == count) return;
    t->setRowCount(count);
    t->setFixedHeight(30 + 27*std::clamp(count,1,3));
    for (int i=old; i<count; ++i)
        for (int j=0; j<t->columnCount(); ++j) {
            auto *item = new QTableWidgetItem;
            item->setTextAlignment(Qt::AlignCenter);
            t->setItem(i,j,item);
        }
}
void cells(QTableWidget *t, int row, const QStringList &values) {
    for (int col=0; col<values.size(); ++col)
        t->item(row,col)->setText(values.at(col));
}
QLabel *caption(const QString &text, const QString &role) {
    auto *l=new QLabel(text);
    l->setObjectName(role);
    l->setTextFormat(Qt::PlainText);
    return l;
}

struct VolumeRow {
    QLabel *mount;
    QProgressBar *used;
    QLabel *amount;
};
} // namespace

struct OverviewPage::Impl : QObject {
    QTableWidget *fleet=table({"设备","架构","CPU","内存","接收 RX","发送 TX","进程","运行时间"});
    QTableWidget *hot=table({"进程名","PID","CPU","内存"});
    Trend *cpu=new Trend, *memory=new Trend,*network=new Trend;
    Peaks *peaks=new Peaks;
    QLabel *online=caption({},"live"), *title=caption({},"section"),*info=caption({},"muted");
    QLabel *interfaceLabel=caption({},"muted");
    QGridLayout *volumes=new QGridLayout;
    QList<VolumeRow> volumeRows;

    explicit Impl(OverviewPage *page) : QObject(page) {
        auto *layout=new QVBoxLayout(page);
        layout->setContentsMargins(0,0,0,0);
        layout->setSpacing(6);
        auto *top=new QHBoxLayout;
        top->addWidget(caption("设备总览","heading"));
        top->addSpacing(8);
        top->addWidget(online);
        top->addStretch();
        top->addWidget(interfaceLabel);
        layout->addLayout(top);
        fleet->setObjectName("fleet");
        fleet->horizontalHeader()->setSectionResizeMode(3,QHeaderView::ResizeToContents);
        layout->addWidget(fleet);
        auto *bar=new QHBoxLayout;
        bar->addWidget(title);
        bar->addSpacing(8);
        info->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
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
        hot->setObjectName("leaders");
        setRows(hot,3);
        hot->horizontalHeader()->setSectionResizeMode(0,QHeaderView::ResizeToContents);
        rankLayout->addWidget(hot);
        auto *disk=new QFrame;
        disk->setObjectName("panel");
        grid->addWidget(disk,2,1);
        auto *dl=new QVBoxLayout(disk);
        auto *diskTitle=caption("文件系统","section");
        diskTitle->setFixedHeight(24);
        dl->addWidget(diskTitle);
        auto *scroll=new QScrollArea;
        scroll->setObjectName("volumeList");
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        scroll->setBackgroundRole(QPalette::Base);
        auto *content=new QWidget;
        content->setBackgroundRole(QPalette::Base);
        content->setLayout(volumes);
        volumes->setContentsMargins(0,0,4,0);
        volumes->setColumnStretch(1,1);
        scroll->setWidget(content);
        dl->addWidget(scroll);
        for (int i=0;i<2;++i) {
            grid->setColumnStretch(i,1);
            grid->setRowStretch(i,1);
        }
        connect(fleet,&QTableWidget::cellClicked,page,[page](int row,int){
            if(page->changeDevice) page->changeDevice(row);
        });
        connect(hot,&QTableWidget::cellClicked,page,[this,page](int row,int){
            int pid=hot->item(row,1)->text().toInt();
            if(pid && page->showProcess) page->showProcess(pid);
        });
        connect(more,&QPushButton::clicked,page,[page]{if(page->showProcess) page->showProcess(0);});
    }

    void showVolumes(const QList<Volume> &data, bool online) {
        const int rows=std::max(1,int(data.size()));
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
            if (i>=data.size()) {
                row.used->hide();
                row.mount->setText(online ? "暂无挂载数据" : "离线");
                row.mount->setToolTip({});
                row.amount->clear();
                continue;
            }
            const auto &fs=data.at(i);
            row.mount->setText(row.mount->fontMetrics().elidedText(fs.mountpoint,Qt::ElideMiddle,155));
            row.mount->setToolTip("<qt>"+fs.mountpoint.toHtmlEscaped()+"</qt>");
            const auto text=online ? capacity(fs.usedGB,fs.totalGB) : QStringLiteral("—");
            row.amount->setText(text);
            row.used->setVisible(text!="—");
            if (text!="—")
                row.used->setValue(qRound(100*std::clamp(fs.usedGB/fs.totalGB,0.,1.)));
        }
    }
};

OverviewPage::OverviewPage(QWidget *p) : QWidget(p), ui_(new Impl(this)) {}

void OverviewPage::refresh(const Snapshot &s,int current) {
    auto &ui=*ui_;
    setRows(ui.fleet,int(s.devices.size()));
    if (current<0 || current>=s.devices.size()) return;
    int count=0;
    for(int i=0; i<s.devices.size(); ++i) {
        const auto &d=s.devices.at(i);
        const auto n=std::count_if(d.processes.cbegin(),d.processes.cend(),[](const auto &p){
            return !p.exited && !p.uncertain;
        });
        if(d.online) {
            ++count;
            const auto rate=[&d](double value) {
                return d.live ? NetworkScale(value).rate(value) : num(value)+" MB/s";
            };
            cells(ui.fleet,i,{d.name,d.arch,percent(d.cpu),capacity(d.memoryGB,d.totalGB),
                rate(d.rx),rate(d.tx),QString::number(n)+(d.processesComplete ? "" : " · 部分"),d.uptime});
        } else cells(ui.fleet,i,{d.name,d.arch,"—","—","—","—","—","离线"});
    }
    ui.online->setText(QString("%1 台在线").arg(count));
    if(ui.fleet->currentRow()!=current) {
        ui.fleet->selectRow(current);
        ui.fleet->scrollToItem(ui.fleet->item(current,0));
    }
    const auto &d=s.devices.at(current);
    ui.title->setText(ui.title->fontMetrics().elidedText(d.name,Qt::ElideRight,200)+(d.online?"":"  ·  离线"));
    QStringList details;
    if (!d.os.isEmpty()) details << d.os;
    if (!d.arch.isEmpty()) details << d.arch;
    if (!d.corePeaks.isEmpty()) details << QString::number(d.corePeaks.size())+" 核";
    if (d.live && d.online && d.collectorPid>0)
        details << QString("采集器 PID %1").arg(d.collectorPid) << QString("采样耗时 %1 ms").arg(num(d.sampleMs));
    ui.info->setText(details.join("    ·    "));
    ui.cpu->setData("CPU 使用率",d.online?percent(d.cpu):"—",{{"",blue,d.cpuHistory}},0,100,"%");
    ui.memory->setData("内存",d.online?capacity(d.memoryGB,d.totalGB):"—",
                       {{"",violet,d.memoryHistory}},0,std::isfinite(d.totalGB)?d.totalGB:1,"GB");
    if (d.live) {
        const auto nic=d.interfaceName.isEmpty()?QStringLiteral("—"):d.interfaceName;
        ui.interfaceLabel->setText("网络接口   "+nic);
        drawLiveNetwork(ui.network,nic+"  吞吐量",&d,&d,false);
        ui.showVolumes(d.volumes,d.online);
    } else {
        ui.interfaceLabel->setText("网络接口   eth0");
        const bool tx=current==0;
        ui.network->setData(tx ? "eth0 发送 TX" : "eth0 接收 RX",d.online?num(tx?d.tx:d.rx)+" MB/s":"—",
                            {{"",teal,tx?d.txHistory:d.rxHistory}},current==1 ? 0 : 250,current==1 ? 250 : 400,"MB/s");
        ui.showVolumes({{"/",42.8+current*12.5,128},{"/data",186.4+current*12.5,512}},d.online);
    }
    ui.peaks->online=d.online;
    ui.peaks->cores=d.online?d.corePeaks:QVector<double>{};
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
