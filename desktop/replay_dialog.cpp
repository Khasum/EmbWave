#include "replay_dialog.h"
#include "replay_decoder.h"
#include "replay_source.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QVBoxLayout>

namespace monitor {

struct ReplayDialog::Impl : QObject {
    ReplayDialog *dialog;
    ReplaySource source;
    ReplayDecoder decoder;
    QString path;
    QLabel *status=new QLabel;
    QLabel *metadata=new QLabel;
    QTableWidget *table=new QTableWidget;
    QLineEdit *time=new QLineEdit;
    QPushButton *previous=new QPushButton("上一条");
    QPushButton *next=new QPushButton("下一条");

    explicit Impl(ReplayDialog *d,QString p):QObject(d),dialog(d),path(std::move(p)) {
        dialog->setWindowTitle("EmbWave · 离线录制");
        dialog->resize(980,620);
        auto *outer=new QVBoxLayout(dialog);
        metadata->setTextFormat(Qt::PlainText);
        metadata->setWordWrap(true);
        outer->addWidget(metadata);
        table->setColumnCount(5);
        table->setHorizontalHeaderLabels({"序号","类型","设备时间 / ns","载荷 / bytes","状态"});
        table->setSelectionBehavior(QAbstractItemView::SelectRows);
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table->setAlternatingRowColors(true);
        outer->addWidget(table,1);
        auto *bar=new QHBoxLayout;
        bar->addWidget(previous);
        bar->addWidget(next);
        bar->addWidget(new QLabel("定位设备时间"));
        time->setPlaceholderText("例如 1000000000");
        bar->addWidget(time,1);
        auto *seek=new QPushButton("定位");
        bar->addWidget(seek);
        outer->addLayout(bar);
        status->setTextFormat(Qt::PlainText);
        status->setWordWrap(true);
        outer->addWidget(status);
        connect(previous,&QPushButton::clicked,this,[this]{
            RecordingEntry entry;
            if (source.previous(entry)) refresh(entry.sequence);
        });
        connect(next,&QPushButton::clicked,this,[this]{
            RecordingEntry entry;
            if (source.next(entry)) refresh(entry.sequence);
        });
        connect(seek,&QPushButton::clicked,this,[this]{
            bool ok=false;
            const auto ns=time->text().trimmed().toULongLong(&ok);
            if (ok && source.seekDeviceNs(ns) && source.current()) refresh(source.current()->sequence);
            else status->setText("没有找到不小于该设备时间的有效记录。");
        });
        QString error;
        if (!source.open(path,error)) {
            metadata->setText("无法打开录制文件");
            status->setText(error);
            previous->setEnabled(false);
            next->setEnabled(false);
            seek->setEnabled(false);
            return;
        }
        const auto &m=source.metadata();
        const auto decoded=decoder.decode(source,m["arch"].toString());
        metadata->setText(QString("文件   %1\n会话   %2\n架构   %3\n记录块   %4 · 有设备时间 %5")
            .arg(path,m["sessionId"].toString("—"),m["arch"].toString("—"))
            .arg(source.size()).arg(source.timedEntryCount()));
        for (int i=0;i<source.entries().size() && i<20000;++i) {
            const auto &entry=source.entries().at(i);
            table->insertRow(i);
            table->setItem(i,0,new QTableWidgetItem(QString::number(entry.sequence)));
            table->setItem(i,1,new QTableWidgetItem(ReplaySource::kindName(entry.kind)));
            table->setItem(i,2,new QTableWidgetItem(entry.deviceNs?QString::number(entry.deviceNs):"—"));
            table->setItem(i,3,new QTableWidgetItem(QString::number(entry.payload.size())));
            table->setItem(i,4,new QTableWidgetItem(decoder.statusAt(i)));
        }
        const auto decodeSummary=QString("快照 %1 · EWF1 %2 · 点 JSON %3 · 配置 %4 · Gap %5 · 无效 %6")
            .arg(decoded.snapshots).arg(decoded.fastBlocks).arg(decoded.pointFrames)
            .arg(decoded.configs).arg(decoded.gaps).arg(decoded.invalid);
        if (source.size()>20000) status->setText("仅显示前 20,000 个记录块。"+decodeSummary);
        else status->setText(source.statusText()+"\n"+decodeSummary);
        previous->setEnabled(false);
        next->setEnabled(source.size()>0);
        if (source.size()>0) {
            RecordingEntry entry;
            source.next(entry);
            refresh(entry.sequence);
        }
    }

    void refresh(quint64 sequence) {
        int row=-1;
        for (int i=0;i<table->rowCount();++i)
            if (table->item(i,0)->text()==QString::number(sequence)) {row=i;break;}
        if (row>=0) {
            table->selectRow(row);
            table->scrollToItem(table->item(row,0),QAbstractItemView::PositionAtCenter);
        }
        previous->setEnabled(source.position()>0);
        next->setEnabled(source.position()+1<source.size());
        const auto *entry=source.current();
        if (entry) status->setText(QString("当前序号 %1 · %2 · %3")
            .arg(entry->sequence).arg(ReplaySource::kindName(entry->kind)).arg(source.statusText()));
    }
};

ReplayDialog::ReplayDialog(QString path,QWidget *parent):QDialog(parent),impl_(std::make_unique<Impl>(this,std::move(path))) {}
ReplayDialog::~ReplayDialog()=default;

} // namespace monitor
