#include "frame_compare_panel.h"
#include "frame_compare.h"

#include <QComboBox>
#include <QColor>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <limits>

namespace monitor {
namespace {
template<class T> T *named(T *w,const QString &name) {w->setObjectName(name);return w;}
QString identity(const FrameRow &row) {
    return row.qualifier.isEmpty()?row.key:row.key+" / "+row.qualifier;
}
QString signedNsText(qint64 value,bool showPlus=false) {
    const bool negative=value<0;
    const quint64 magnitude=negative?quint64(-(value+1))+1:quint64(value);
    const QString prefix=negative?QStringLiteral("−"):
        (showPlus && value>0?QStringLiteral("+"):QString{});
    if (magnitude%1000)
        return prefix+QString::number(magnitude/1000)+"."+
            QString::number(magnitude%1000).rightJustified(3,'0')+" μs";
    return prefix+QString::number(magnitude/1000)+" μs";
}
QString displayDifference(QString value) {
    if (value.isEmpty() || value=="0" || value.startsWith('-') ||
        value.startsWith(QChar(0x2212)) || !value.at(0).isDigit()) return value;
    return "+"+value;
}
std::optional<qint64> durationValue(const std::optional<quint64> &value) {
    if (!value || *value>quint64(std::numeric_limits<qint64>::max())) return {};
    return qint64(*value);
}
std::optional<qint64> difference(const std::optional<qint64> &other,
                                 const std::optional<qint64> &base) {
    if (!other || !base) return {};
    if ((*other>0 && *base<std::numeric_limits<qint64>::min()+*other) ||
        (*other<0 && *base>std::numeric_limits<qint64>::max()+*other)) return {};
    return *other-*base;
}
const FrameRow *findRow(const QList<FrameRow> &rows,quint64 id) {
    for (const auto &row:rows) if (row.id==id) return &row;
    return nullptr;
}
std::optional<quint64> hitTime(const FrameRow &row,int lane) {
    if (lane<0 || lane>=row.hits.size() || row.hits.at(lane).size()!=1) return {};
    return row.hits.at(lane).front().ns;
}
struct IntegerValue { bool negative=false; quint64 magnitude=0; };
bool validField(const PointField &field) {
    if (field.name.isEmpty() || field.type.isEmpty() || field.kind.size()!=1) return false;
    if (!QStringLiteral("uibf").contains(field.kind) ||
        (field.bytes!=1 && field.bytes!=2 && field.bytes!=4 && field.bytes!=8)) return false;
    return field.kind!="f" || field.bytes==4 || field.bytes==8;
}
bool parseInteger(const PointField &field,const QString &text,IntegerValue &out) {
    if (!validField(field) || (field.kind!="u" && field.kind!="i" && field.kind!="b") || text.isEmpty()) return false;
    bool ok=false;
    if (field.kind=="i") {
        const auto value=text.toLongLong(&ok);
        if (!ok) return false;
        const quint64 minMagnitude=field.bytes==8 ? (quint64(std::numeric_limits<qint64>::max())+1) :
            (quint64(1)<<(field.bytes*8-1));
        const quint64 maxMagnitude=field.bytes==8 ? quint64(std::numeric_limits<qint64>::max()) : minMagnitude-1;
        const quint64 magnitude=value<0 ? (quint64(-(value+1))+1) : quint64(value);
        if ((value<0 && magnitude>minMagnitude) || (value>=0 && magnitude>maxMagnitude)) return false;
        out={value<0,magnitude};
        return true;
    }
    if (text.startsWith('-')) return false;
    const auto value=text.toULongLong(&ok);
    if (!ok) return false;
    const quint64 maxValue=field.bytes==8 ? std::numeric_limits<quint64>::max() :
        ((quint64(1)<<(field.bytes*8))-1);
    if (value>maxValue || (field.kind=="b" && value>1)) return false;
    out={false,value};
    return true;
}
QString integerDiff(const IntegerValue &a,const IntegerValue &b) {
    bool negative=false;
    quint64 magnitude=0;
    if (a.negative!=b.negative) {
        negative=b.negative;
        magnitude=a.magnitude+b.magnitude;
    } else if (b.magnitude>=a.magnitude) {
        negative=b.negative;
        magnitude=b.magnitude-a.magnitude;
    } else {
        negative=!a.negative;
        magnitude=a.magnitude-b.magnitude;
    }
    if (!magnitude) return "0";
    return (negative?"−":"")+QString::number(magnitude);
}
QString fieldMeta(const PointField &field) {
    return "id="+QString::number(field.id)+" · "+field.type+" / "+field.kind+" / "+QString::number(field.bytes)+" B";
}
QString laneIssue(const FrameRow &row,int lane) {
    if (lane<0 || lane>=row.hits.size() || row.hits.at(lane).isEmpty()) return "缺测";
    if (row.hits.at(lane).size()>1) return "歧义";
    quint64 prior=0;
    bool have=false;
    for (int i=0;i<=lane && i<row.hits.size();++i) {
        if (row.hits.at(i).size()!=1) continue;
        const auto stamp=row.hits.at(i).front().ns;
        if (have && stamp<prior) return "逆序";
        prior=stamp;
        have=true;
    }
    return {};
}
QString scalarDiff(const PointField &field,const QString &a,const QString &b,bool *compatible) {
    *compatible=false;
    if (!validField(field)) return "不兼容";
    if (field.kind=="f") {
        bool okA=false,okB=false;
        const auto va=a.toDouble(&okA),vb=b.toDouble(&okB);
        if (!okA || !okB || !std::isfinite(va) || !std::isfinite(vb)) return "不兼容";
        *compatible=true;
        return QString::number(vb-va,'g',12);
    }
    IntegerValue va,vb;
    if (!parseInteger(field,a,va) || !parseInteger(field,b,vb)) return "不兼容";
    *compatible=true;
    return integerDiff(va,vb);
}
const PointEvent *eventFor(const PointTrack &track,quint64 ordinal) {
    for (const auto &event:track.displayed().events())
        if (event.ordinal==ordinal) return &event;
    return nullptr;
}
} // namespace

FrameCompareDialog::FrameCompareDialog(QWidget *parent,const PointGroup &group,
                                       const QList<FrameRow> &rows,const QStringList &tags,
                                       quint64 first,quint64 second)
    : QDialog(parent),group_(group),rows_(rows),tags_(tags) {
    setObjectName("frameCompareDialog");
    setWindowTitle("双帧对比 · 共同零点与差值");
    auto *layout=new QVBoxLayout(this);
    auto *controls=new QHBoxLayout;
    first_=named(new QComboBox,"frameCompareFirst");
    second_=named(new QComboBox,"frameCompareSecond");
    zero_=named(new QComboBox,"frameCompareZero");
    for (const auto &row:rows_) {
        const auto text="帧 "+identity(row);
        first_->addItem(text,QVariant::fromValue(row.id));
        second_->addItem(text,QVariant::fromValue(row.id));
    }
    auto select=[&](QComboBox *box,quint64 id) {
        const auto index=box->findData(QVariant::fromValue(id));
        if (index>=0) box->setCurrentIndex(index);
    };
    if (first) select(first_,first);
    if (second) select(second_,second);
    if (first_->currentIndex()==second_->currentIndex() && second_->count()>1)
        second_->setCurrentIndex(first_->currentIndex()==0?1:0);
    controls->addWidget(new QLabel("基准帧"));
    controls->addWidget(first_);
    controls->addWidget(new QLabel("对比帧"));
    controls->addWidget(second_);
    controls->addWidget(new QLabel("共同零点"));
    controls->addWidget(zero_);
    layout->addLayout(controls);
    warning_=named(new QLabel,"frameCompareWarning");
    warning_->setWordWrap(true);
    layout->addWidget(warning_);
    table_=named(new QTableWidget,"frameCompareTable");
    table_->setColumnCount(8);
    table_->setHorizontalHeaderLabels({"阶段 / 变量","基准","对比","对比 − 基准","字段兼容","基准阶段","对比阶段","阶段差"});
    table_->setAlternatingRowColors(true);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->horizontalHeader()->setStretchLastSection(true);
    table_->horizontalHeader()->setSectionResizeMode(0,QHeaderView::Stretch);
    layout->addWidget(table_,1);
    auto *buttons=new QDialogButtonBox(QDialogButtonBox::Close);
    auto *locateA=buttons->addButton("定位基准帧",QDialogButtonBox::ActionRole);
    auto *locateB=buttons->addButton("定位对比帧",QDialogButtonBox::ActionRole);
    locateA->setObjectName("frameCompareLocateFirst");
    locateB->setObjectName("frameCompareLocateSecond");
    layout->addWidget(buttons);
    QObject::connect(first_,&QComboBox::currentIndexChanged,this,[this]{render();});
    QObject::connect(second_,&QComboBox::currentIndexChanged,this,[this]{render();});
    QObject::connect(zero_,&QComboBox::currentIndexChanged,this,[this]{render();});
    QObject::connect(buttons,&QDialogButtonBox::rejected,this,&QDialog::reject);
    QObject::connect(locateA,&QPushButton::clicked,this,[this] {
        if (locate && first_->currentData().isValid()) locate(first_->currentData().toULongLong(),zero_->currentData().toInt());
    });
    QObject::connect(locateB,&QPushButton::clicked,this,[this] {
        if (locate && second_->currentData().isValid()) locate(second_->currentData().toULongLong(),zero_->currentData().toInt());
    });
    QObject::connect(table_,&QTableWidget::cellDoubleClicked,this,[this](int row,int column) {
        if (!locate || row<0 || row>=table_->rowCount()) return;
        auto *name=table_->item(row,0);
        if (!name) return;
        bool ok=false;
        const int lane=name->data(Qt::UserRole).toInt(&ok);
        if (!ok || lane<0) return;
        quint64 id=0;
        if (column==1 || column==5) id=first_->currentData().toULongLong();
        else if (column==2 || column==6) id=second_->currentData().toULongLong();
        if (id) locate(id,lane);
    });
    resize(980,620);
    render();
}

void FrameCompareDialog::syncComparison() {
    if (!comparisonChanged) return;
    const auto *a=findRow(rows_,first_->currentData().toULongLong());
    const auto *b=findRow(rows_,second_->currentData().toULongLong());
    if (!a || !b || a==b) {
        comparisonChanged(0,0,-1);
        return;
    }
    bool ok=false;
    const int zero=zero_->currentData().toInt(&ok);
    comparisonChanged(a->id,b->id,ok?zero:-1);
}

void FrameCompareDialog::render() {
    table_->clearContents();
    const auto *a=findRow(rows_,first_->currentData().toULongLong());
    const auto *b=findRow(rows_,second_->currentData().toULongLong());
    if (!a || !b || a==b) {
        warning_->setText("请选择两个不同的有效帧。");
        table_->setRowCount(0);
        syncComparison();
        return;
    }
    const QVariant selectedZero=zero_->currentData();
    {
        QSignalBlocker blocker(zero_);
        zero_->clear();
        for (int i=0;i<tags_.size();++i)
            if (hitTime(*a,i) && hitTime(*b,i)) zero_->addItem(tags_.at(i),i);
        const int old=selectedZero.toInt();
        const int index=zero_->findData(old);
        if (index>=0) zero_->setCurrentIndex(index);
        else if (zero_->count()) zero_->setCurrentIndex(0);
    }
    bool hasZero=false;
    const int zero=zero_->currentData().toInt(&hasZero);
    syncComparison();
    const auto comparison=compareFrames(tags_,*a,*b,hasZero?zero:-1);
    QStringList warnings;
    if (comparison.issue!=FrameCompareIssue::None)
        warnings.append(frameCompareIssueText(comparison.issue));
    for (int i=0;i<tags_.size();++i) {
        const auto issueA=laneIssue(*a,i),issueB=laneIssue(*b,i);
        if (!issueA.isEmpty() || !issueB.isEmpty())
            warnings.append(QString("%1（基准:%2，对比:%3）").arg(tags_.at(i),issueA.isEmpty()?"完整":issueA,
                                                                  issueB.isEmpty()?"完整":issueB));
    }
    const auto warning=warnings.join(" ");
    const auto context=QString("基准帧 %1 · 对比帧 %2").arg(identity(*a),identity(*b));
    warning_->setText(warning.isEmpty()?
                      context+" · 以 "+tags_.value(zero)+" 为共同零点，正值表示对比帧更晚。":
                      context+" · "+warning);
    struct Cell {QString name,a,b,d,compat,ad,bd,dd; int lane=-1;};
    QList<Cell> cells;
    for (int lane=0;lane<comparison.stages.size();++lane) {
        const auto &stage=comparison.stages.at(lane);
        const auto text=[](const std::optional<qint64> &value) {
            return value?signedNsText(*value):QStringLiteral("—");
        };
        const auto diffText=[](const std::optional<qint64> &value) {
            return value?signedNsText(*value,true):QStringLiteral("—");
        };
        QString name=stage.tag;
        if (stage.issue!=StageCompareIssue::None) name += " · "+stageCompareIssueText(stage.issue);
        cells.append({name,text(stage.baseOffsetNs),text(stage.otherOffsetNs),
                      diffText(stage.offsetDeltaNs),
                      stage.issue==StageCompareIssue::None?"有效":stageCompareIssueText(stage.issue),
                      text(stage.baseDurationNs),text(stage.otherDurationNs),
                      diffText(stage.durationDeltaNs),lane});
    }
    if (tags_.size()>=2) {
        const auto baseDuration=durationValue(a->duration(0,tags_.size()-1));
        const auto otherDuration=durationValue(b->duration(0,tags_.size()-1));
        const auto totalDelta=difference(otherDuration,baseDuration);
        const auto text=[](const std::optional<qint64> &value) {
            return value?signedNsText(*value):QStringLiteral("—");
        };
        const auto diffText=[](const std::optional<qint64> &value) {
            return value?signedNsText(*value,true):QStringLiteral("—");
        };
        const auto endpoints=baseDuration && otherDuration?"有效":"端点缺测";
        cells.append({"端到端（"+tags_.first()+" → "+tags_.last()+"）",
                      text(baseDuration),text(otherDuration),diffText(totalDelta),
                      endpoints,"","","",-1});
    }
    // Add scalar snapshots from the same captured events. A missing or
    // ambiguous event remains visible with its reason instead of disappearing.
    for (int i=0;i<tags_.size();++i) {
        const auto it=group_.tracks.find(tags_.at(i));
        if (it==group_.tracks.end()) continue;
        const auto &track=it->second;
        const bool uniqueA=i<a->hits.size() && a->hits[i].size()==1;
        const bool uniqueB=i<b->hits.size() && b->hits[i].size()==1;
        const auto *ea=uniqueA?eventFor(track,a->hits[i].front().ordinal):nullptr;
        const auto *eb=uniqueB?eventFor(track,b->hits[i].front().ordinal):nullptr;
        for (int j=0;j<track.capture.size();++j) {
            const auto &field=track.capture.at(j);
            if (track.capture.at(j).name.isEmpty()) continue;
            const QString va=ea && j<ea->values.size() && !ea->values.at(j).isNull()?ea->values.at(j):QString{};
            const QString vb=eb && j<eb->values.size() && !eb->values.at(j).isNull()?eb->values.at(j):QString{};
            QString compat=fieldMeta(field),diff;
            if (!uniqueA || !uniqueB) {
                compat="关联";
                if (!uniqueA) compat+=" 基准"+laneIssue(*a,i);
                if (!uniqueB) compat+=" 对比"+laneIssue(*b,i);
                diff="缺测";
            } else if (!ea || !eb) {
                compat="事件缺失";
                diff="缺测";
            } else if (j>=ea->values.size() || j>=eb->values.size()) {
                compat="字段数量不匹配";
                diff="不兼容";
            } else if (va.isEmpty() || vb.isEmpty()) {
                compat="缺测";
                diff="缺测";
            } else {
                bool compatible=false;
                diff=displayDifference(scalarDiff(field,va,vb,&compatible));
                compat=compatible?"兼容 · "+fieldMeta(field):"不兼容 · "+fieldMeta(field);
            }
            cells.append({tags_.at(i)+"."+field.name,va.isEmpty()?"—":va,
                          vb.isEmpty()?"—":vb,diff,compat,"","","",i});
        }
    }
    table_->setRowCount(cells.size());
    for (int r=0;r<cells.size();++r) {
        const auto &c=cells.at(r);
        const QString values[]{c.name,c.a,c.b,c.d,c.compat,c.ad,c.bd,c.dd};
        const bool summary=r==comparison.stages.size();
        for (int col=0;col<8;++col) {
            auto *item=new QTableWidgetItem(values[col]);
            if (col==0) item->setData(Qt::UserRole,c.lane);
            if (summary) {
                auto font=item->font();
                font.setBold(true);
                item->setFont(font);
                item->setBackground(QColor(90,120,150,35));
            }
            if ((col==3 || col==7) && values[col].startsWith('+'))
                item->setForeground(QColor("#3fa9f5"));
            else if ((col==3 || col==7) &&
                     (values[col].startsWith('-') || values[col].startsWith(QChar(0x2212))))
                item->setForeground(QColor("#e68a8a"));
            if (col==1 || col==5)
                item->setToolTip("双击定位基准帧");
            else if (col==2 || col==6)
                item->setToolTip("双击定位对比帧");
            table_->setItem(r,col,item);
        }
    }
    table_->resizeRowsToContents();
}
} // namespace monitor
