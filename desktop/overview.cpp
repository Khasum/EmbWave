#include "widgets.h"
#include <QGridLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>
#include <algorithm>

namespace monitor {
namespace {
QString num(double n) { return QString::number(n, 'f', 1); }
class Peaks final : public QWidget {
public:
    QVector<double> cores;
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
            p.drawText(rect(),Qt::AlignCenter,"离线");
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
        for (int i=0; i<cores.size(); ++i) {
            const qreal x=47+i*dx;
            const qreal y=base-h*cores[i]/100.;
            const auto color=cores[i]>95 ? amber : blue;
            p.fillRect(QRectF(x+dx*.13,y,dx*.74,base-y),light ? color.darker(112):color);
            p.drawText(QRectF(x,base+3,dx,20),Qt::AlignCenter,QString::number(i));
            if (dx>29) p.drawText(QRectF(x,y-18,dx,17),Qt::AlignCenter,dx>43 ? num(cores[i])+"%" : QString::number(qRound(cores[i])));
        }
    }
};

QTableWidget *table(const QStringList &headers) {
    auto *t = new QTableWidget(3,int(headers.size()));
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
    t->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    for (int i=0; i<t->rowCount(); ++i)
        for (int j=0; j<t->columnCount(); ++j) {
            auto *item = new QTableWidgetItem;
            item->setTextAlignment(Qt::AlignCenter);
            t->setItem(i,j,item);
        }
    return t;
}
void cells(QTableWidget *t, int row, const QStringList &values) {
    for (int col=0; col<values.size(); ++col)
        t->item(row,col)->setText(values.at(col));
}
QLabel *caption(const QString &text, const QString &role) {
    auto *l=new QLabel(text);
    l->setObjectName(role);
    return l;
}
} // namespace

struct OverviewPage::Impl : QObject {
    QTableWidget *fleet=table({"设备","架构","CPU","内存","接收 RX","发送 TX","进程","运行时间"});
    QTableWidget *hot=table({"进程名","PID","CPU","内存"});
    Trend *cpu=new Trend, *memory=new Trend,*network=new Trend;
    Peaks *peaks=new Peaks;
    QLabel *online=caption({},"live"), *title=caption({},"section"),*info=caption({},"muted");
    QLabel *amount[2]{};
    QProgressBar *used[2]{};

    explicit Impl(OverviewPage *page) : QObject(page) {
        auto *layout=new QVBoxLayout(page);
        layout->setContentsMargins(0,0,0,0);
        layout->setSpacing(6);
        auto *top=new QHBoxLayout;
        top->addWidget(caption("设备总览","heading"));
        top->addSpacing(8);
        top->addWidget(online);
        top->addStretch();
        top->addWidget(caption("网络接口   eth0","muted"));
        layout->addLayout(top);
        fleet->setObjectName("fleet");
        fleet->horizontalHeader()->setSectionResizeMode(3,QHeaderView::ResizeToContents);
        layout->addWidget(fleet);
        auto *bar=new QHBoxLayout;
        bar->addWidget(title);
        bar->addSpacing(8);
        bar->addWidget(info);
        bar->addStretch();
        bar->addWidget(caption("最近 60 秒","muted"));
        layout->addLayout(bar);
        auto *grid=new QGridLayout;
        layout->addLayout(grid,1);
        grid->addWidget(cpu,0,0);
        grid->addWidget(memory,0,1);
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
        hot->horizontalHeader()->setSectionResizeMode(0,QHeaderView::ResizeToContents);
        rankLayout->addWidget(hot);
        auto *disk=new QFrame;
        disk->setObjectName("panel");
        grid->addWidget(disk,2,1);
        auto *dl=new QGridLayout(disk);
        auto *diskTitle=caption("文件系统","section");
        diskTitle->setFixedHeight(24);
        dl->addWidget(diskTitle,0,0,1,3);
        for(int i=0; i<2; ++i) {
            dl->addWidget(new QLabel(i ? "/data" : "/"),i+1,0);
            used[i]=new QProgressBar;
            used[i]->setTextVisible(false);
            used[i]->setFixedHeight(9);
            amount[i]=new QLabel;
            dl->addWidget(used[i],i+1,1,Qt::AlignVCenter);
            dl->addWidget(amount[i],i+1,2);
        }
        dl->setColumnStretch(1,1);
        dl->setRowStretch(1,1);
        dl->setRowStretch(2,1);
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
};

OverviewPage::OverviewPage(QWidget *p) : QWidget(p), ui_(new Impl(this)) {}

void OverviewPage::refresh(const Snapshot &s,int current) {
    auto &ui=*ui_;
    if (current<0 || current>=s.devices.size()) return;
    int count=0;
    for(int i=0; i<s.devices.size() && i<ui.fleet->rowCount(); ++i) {
        const auto &d=s.devices.at(i);
        const auto n=std::count_if(d.processes.cbegin(),d.processes.cend(),[](auto &p){return !p.exited;});
        if(d.online) {
            ++count;
            cells(ui.fleet,i,{d.name,d.arch,num(d.cpu)+"%",num(d.memoryGB)+" / "+QString::number(d.totalGB)+" GB",
                num(d.rx)+" MB/s", num(d.tx)+" MB/s",QString::number(n),d.uptime});
        } else cells(ui.fleet,i,{d.name,d.arch,"—","—","—","—","—","离线"});
    }
    ui.online->setText(QString("%1 台在线").arg(count));
    if(ui.fleet->currentRow()!=current) ui.fleet->selectRow(current);
    const auto &d=s.devices.at(current);
    ui.title->setText(d.name+(d.online?"":"  ·  离线"));
    ui.info->setText(QString("%1    ·    %2    ·    %3 核").arg(d.os,d.arch).arg(d.corePeaks.size()));
    ui.cpu->setData("CPU 使用率",d.online?num(d.cpu)+"%":"—",{{"",blue,d.cpuHistory}},0,100,"%");
    ui.memory->setData("内存",d.online?num(d.memoryGB)+" / "+QString::number(d.totalGB)+" GB":"—",
                       {{"",violet,d.memoryHistory}},0,d.totalGB,"GB");
    const bool tx=current==0;
    ui.network->setData(tx ? "eth0 发送 TX" : "eth0 接收 RX",d.online?num(tx?d.tx:d.rx)+" MB/s":"—",
                        {{"",teal,tx?d.txHistory:d.rxHistory}},current==1 ? 0 : 250,current==1 ? 250 : 400,"MB/s");
    ui.peaks->cores=d.online?d.corePeaks:QVector<double>{};
    ui.peaks->update();
    QList<const Process*> list;
    for(const auto &p:d.processes) if(!p.exited && d.online) list.push_back(&p);
    std::sort(list.begin(),list.end(),[](auto a,auto b){return a->cpu>b->cpu;});
    for(int i=0;i<3;++i) {
        auto *p=list.value(i);
        if(p) cells(ui.hot,i,{p->name,QString::number(p->pid),num(p->cpu)+"%",num(p->rssMiB)+" MiB"});
        else cells(ui.hot,i,{"—","—","—","—"});
    }
    for(int i=0;i<2;++i) {
        const int total=i?512:128;
        const double used=(i?186.4:42.8)+current*12.5;
        ui.amount[i]->setText(d.online?num(used)+" / "+QString::number(total)+" GB":"—");
        ui.used[i]->setVisible(d.online);
        ui.used[i]->setValue(qRound(100*used/total));
    }
}
} // namespace monitor
