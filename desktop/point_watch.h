#pragma once

#include "fast_history.h"
#include "point_history.h"

#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QSignalBlocker>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <algorithm>

namespace monitor {

// Checkboxes configure the next ARM. The independent capture list controls
// which rows show historical values, even when the next selection changes.
class PointWatch final : public QWidget {
    QTreeWidget *tree=new QTreeWidget;
    QLabel *status=new QLabel;
    QLineEdit *search=new QLineEdit;
    QList<PointField> fields;
    QList<int> selected;
    QString note;
    bool editable=false;
    static constexpr int limit=8;

    void filter() {
        const auto find=search->text().trimmed();
        for(int i=0;i<fields.size();++i) {
            const auto &f=fields.at(i);
            tree->topLevelItem(i)->setHidden(!f.name.contains(find,Qt::CaseInsensitive)
                                             && !f.type.contains(find,Qt::CaseInsensitive));
        }
    }
    void describe() {
        const int available=std::count_if(fields.cbegin(),fields.cend(),
            [](const auto &f){return f.reason.isEmpty();});
        QString line=QString("Watch · 命中快照    %1 / %2").arg(selected.size()).arg(limit);
        if (available) line+=QString("    ·    可选 %1 项").arg(available);
        if (!note.isEmpty()) line+="    ·    "+note;
        else if (!available) line+="    ·    无可用局部变量，仍可记录事件";
        status->setText(line);
        status->setToolTip(Qt::convertFromPlainText(line+"\n勾选配置下一次采集。未勾选时仅记录事件。值列显示本次或上次采集的命中值。"));
    }
    void toggle(QTreeWidgetItem *r) {
        const QSignalBlocker guard(tree);
        const int id=r->data(0,Qt::UserRole).toInt();
        const bool checked=r->checkState(0)==Qt::Checked;
        if (!editable || !fields.at(id).reason.isEmpty() || (checked && selected.size()>=limit)) {
            r->setCheckState(0,selected.contains(id)?Qt::Checked:Qt::Unchecked);
            if (editable && checked && selected.size()>=limit) status->setText("最多同时采集 8 个变量，请先取消一项。");
            return;
        }
        if (checked) {
            if (!selected.contains(id)) selected.append(id);
        } else selected.removeAll(id);
        describe();
    }

public:
    PointWatch() {
        auto *box=new QVBoxLayout(this);
        box->setContentsMargins(0,0,0,0);
        box->setSpacing(3);
        auto *bar=new QHBoxLayout;
        status->setObjectName("pointLocalStatus");
        status->setTextFormat(Qt::PlainText);
        status->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        bar->addWidget(status,1);
        search->setObjectName("pointSearch");
        search->setPlaceholderText("筛选变量");
        search->setMaximumWidth(135);
        search->setClearButtonEnabled(true);
        bar->addWidget(search);
        box->addLayout(bar);
        tree->setObjectName("pointLocals");
        tree->setRootIsDecorated(false);
        tree->setUniformRowHeights(true);
        tree->setHeaderLabels({"局部变量 / 参数","命中值","类型","位置 / 原因"});
        tree->setAlternatingRowColors(true);
        tree->setMinimumHeight(80);
        tree->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
        tree->setStyleSheet("QTreeView::item{min-height:21px;}");
        tree->header()->setMinimumSectionSize(78);
        tree->header()->resizeSection(0,146);
        tree->header()->resizeSection(1,147);
        tree->header()->resizeSection(2,136);
        tree->header()->resizeSection(3,145);
        box->addWidget(tree,1);
        connect(search,&QLineEdit::textChanged,this,[this]{filter();});
        connect(tree,&QTreeWidget::itemChanged,this,[this](QTreeWidgetItem *row,int column){
            if (column==0) toggle(row);
        });
    }

    void setFields(const QList<PointField> &catalog,const QString &message={}) {
        const QSignalBlocker guard(tree);
        tree->clear();
        fields=catalog;
        selected.clear();
        { QSignalBlocker lock(search); search->clear(); }
        note=message;
        for(const auto &f:fields) {
            auto *item=new QTreeWidgetItem(tree,{f.name,"—",f.type,f.reason.isEmpty()?f.location:f.reason});
            item->setData(0,Qt::UserRole,f.id);
            item->setTextAlignment(1,Qt::AlignRight|Qt::AlignVCenter);
            const auto help=Qt::convertFromPlainText(f.name+" · "+f.type+"\n"+item->text(3));
            for (int col:{0,2,3}) item->setToolTip(col,help);
            if (f.reason.isEmpty()) item->setCheckState(0,Qt::Unchecked);
            else {
                item->setFlags(item->flags() & ~Qt::ItemIsUserCheckable);
                for (int col:{0,1,2,3}) item->setForeground(col,palette().placeholderText());
                item->setToolTip(1,help);
            }
        }
        tree->setVisible(!fields.isEmpty());
        search->setVisible(!fields.isEmpty());
        editable=true;
        setEditable(false);
        describe();
    }

    void setEditable(bool enable) {
        if (editable==enable) return;
        const QSignalBlocker guard(tree);
        editable=enable;
        for (const auto &f:fields) if (f.reason.isEmpty()) {
            auto *row=tree->topLevelItem(f.id);
            row->setFlags(row->flags().setFlag(Qt::ItemIsUserCheckable,editable));
        }
    }

    QList<PointField> selection() const {
        QList<PointField> result;
        for (int i:selected) result.append(fields.at(i));
        return result;
    }

    void restoreSelection(const QList<PointField> &chosen) {
        const QSignalBlocker guard(tree);
        selected.clear();
        for (const auto &f:chosen) {
            if (f.id<0 || f.id>=fields.size() || !fields.at(f.id).reason.isEmpty()) continue;
            selected.append(f.id);
            tree->topLevelItem(f.id)->setCheckState(0,Qt::Checked);
        }
        describe();
    }

    void clearValues() {
        const QSignalBlocker guard(tree);
        for (const auto &f:fields) if(f.reason.isEmpty()) {
            auto *item=tree->topLevelItem(f.id);
            item->setText(1,"—");
            item->setForeground(1,{});
            item->setToolTip(1,{});
        }
    }

    void showEventValues(const QList<PointField> &capture,const PointEvent &event) {
        const QSignalBlocker guard(tree);
        for(int i=0;i<capture.size();++i) {
            const auto &f=capture.at(i);
            if (f.id>=fields.size()) continue;
            const auto &current=fields.at(f.id);
            if (current.name!=f.name || current.type!=f.type || current.location!=f.location
                    || !current.reason.isEmpty()) continue;
            auto *item=tree->topLevelItem(f.id);
            const auto &value=event.values.at(i);
            const QString display=value.isNull()?QString("缺测"):value;
            const auto color=FastHistory::color(i);
            item->setForeground(1,value.isNull()?palette().placeholderText():
                  QBrush(palette().base().color().lightness()>128?color.darker(145):color));
            item->setText(1,display);
            item->setToolTip(1,Qt::convertFromPlainText(QString("#%1 · %2 ns\n%3 = %4")
                               .arg(event.ordinal).arg(event.ns).arg(f.name,display)));
        }
    }
};

} // namespace monitor
