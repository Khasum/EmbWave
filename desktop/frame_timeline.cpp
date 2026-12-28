#include "frame_timeline.h"
#include "fast_history.h"
#include <QMouseEvent>
#include <QPainter>
#include <QWheelEvent>
#include <algorithm>
#include <utility>

namespace monitor {
namespace {
QString us(quint64 ns) {
    QString s=QString::number(ns/1000);
    if (ns%1000) {
        s+='.'+QString::number(ns%1000).rightJustified(3,'0');
        while (s.endsWith('0')) s.chop(1);
    }
    return s;
}

QColor tint(QColor color,int alpha) {
    color.setAlpha(alpha);
    return color;
}
} // namespace

FrameTimeline::FrameTimeline(QWidget *parent) : QWidget(parent) {
    setObjectName("frameTimeline");
    setMinimumSize(220,80);
    setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Expanding);
    setToolTip("按设备单调时钟绘制。点击节点或阶段定位命中，滚轮浏览更多阶段。");
}

void FrameTimeline::setFrame(const QStringList &tags,const FrameRow *row,int selected) {
    if (tags!=tags_) first_=1;
    if (selected!=selected_ && selected>0 && (selected<first_ || selected>=first_+visible_))
        first_=std::max(1,selected-visible_/2);
    tags_=tags;
    selected_=selected;
    frame_=row?*row:FrameRow{};
    update();
}

void FrameTimeline::paintEvent(QPaintEvent *) {
    QPainter p(this);
    const auto pal=palette();
    const bool dark=pal.base().color().lightness()<128;
    const auto muted=pal.placeholderText().color(),grid=pal.mid().color();
    const auto ink=[&](int i) {
        const auto c=FastHistory::color(i);
        return dark?c:c.darker(175);
    };
    p.fillRect(rect(),pal.base());
    p.setPen(grid);
    p.drawRect(rect().adjusted(0,0,-1,-1));
    targets_.clear();
    visible_=0;
    const int n=int(tags_.size());
    const auto &hits=frame_.hits;
    if (n<2 || hits.size()!=n) {
        p.setPen(muted);
        p.drawText(rect(),Qt::AlignCenter,"等待同帧事件");
        return;
    }
    int origin=-1;
    quint64 low=0,high=0;
    for (int i=0;i<n;++i) if (hits[i].size()==1) {
        const auto ns=hits[i].front().ns;
        if (origin<0) {origin=i;low=high=ns;}
        low=std::min(low,ns);
        high=std::max(high,ns);
    }
    // Subtract integer device times before projecting them onto screen coordinates.
    const auto zero=origin<0?0:hits[origin].front().ns;
    const auto span=high-low;
    const auto relative=[&](quint64 ns){return ns<zero?"−"+us(zero-ns):us(ns-zero);};
    const bool compact=height()<125;
    if (compact && p.fontMetrics().height()>16) {
        auto small=p.font();
        small.setPixelSize(12);
        p.setFont(small);
    }
    const auto fm=p.fontMetrics();
    const int h=fm.height(),left=std::max(65,fm.horizontalAdvance("A → B")+25);
    const int top=h+(compact?6:14),bottom=height()-h-5;
    const int right=width()-(compact?13:24);
    const auto at=[&](quint64 ns){return left+(span?double(ns-low)*(right-left)/span:0.0);};
    visible_=std::clamp((bottom-top)/(compact?15:h+1),1,n-1);
    first_=std::clamp(first_,1,n-visible_);
    const double step=double(bottom-top)/visible_;
    p.setPen(muted);
    p.drawText(QRectF(0,0,left-4,top),Qt::AlignCenter,
               origin<0?"无基准":QString("相对 %1").arg(tags_.at(origin)));
    p.drawText(QRectF(0,bottom,left-4,height()-bottom),Qt::AlignCenter,
               visible_==n-1?"μs":QString("%1–%2/%3").arg(first_).arg(first_+visible_-1).arg(n-1));
    p.setPen(grid);
    p.drawLine(left,top,left,bottom);
    p.drawLine(left,top,right,top);
    p.drawLine(left,bottom,right,bottom);
    if (origin>=0) {
        const int labelWidth=std::max({64,fm.horizontalAdvance(relative(low))+18,
                                      fm.horizontalAdvance(relative(high))+18});
        const int ticks=span?std::min<int>(std::min<quint64>(span,16),
                                           std::max(1,(right-left)/labelWidth)):1;
        for (int j=0;j<=(span?ticks:0);++j) {
            const auto value=low+(span/ticks)*j+(span%ticks)*j/ticks;
            const int x=qRound(at(value));
            p.setPen(tint(grid,165));
            p.drawLine(x,top,x,bottom+3);
            p.setPen(muted);
            const auto label=relative(value);
            const int w=fm.horizontalAdvance(label)+4;
            p.drawText(QRectF(std::min(x-w/2,width()-w-3),bottom+3,w,h),Qt::AlignCenter,label);
        }
    }

    p.setRenderHint(QPainter::Antialiasing);
    for (int i=first_;i<first_+visible_;++i) {
        const double y=top+(i-first_)*step;
        const auto color=ink(i);
        const bool active=selected_==i;
        const QRectF line(1,y,width()-2,step);
        targets_.append({line,i});
        if (active) {
            p.fillRect(line,tint(color,28));
            p.fillRect(QRectF(1,y,3,step),color);
        }
        p.setPen(color);
        p.drawText(QRectF(0,y,left-4,step),Qt::AlignCenter,tags_[i-1]+" → "+tags_[i]);
        if (i>first_) {
            p.setPen(tint(grid,145));
            p.drawLine(QPointF(left,y),QPointF(right,y));
        }
        const auto duration=frame_.duration(i-1,i);
        if (!duration) {
            const auto &a=hits[i-1],&b=hits[i];
            const auto reason=a.size()>1 || b.size()>1?"关联歧义":
                a.isEmpty() || b.isEmpty()?"缺测":"顺序异常";
            p.setPen(muted);
            p.drawText(QRectF(left+10,y,right-left-10,step),Qt::AlignVCenter|Qt::AlignLeft,reason);
            continue;
        }
        const double from=at(hits[i-1].front().ns),to=at(hits[i].front().ns);
        const double bar=std::min(36.0,step*0.72);
        const double center=y+step/2;
        p.setPen(QPen(color,active?1.8:1.0));
        p.setBrush(tint(color,active?106:68));
        if (to-from<1) p.drawLine(QPointF(from,center-bar/2),QPointF(from,center+bar/2));
        else p.drawRect(QRectF(from,center-bar/2,to-from,bar));
        const auto label=us(*duration)+" μs";
        const int w=fm.horizontalAdvance(label)+6;
        const bool inside=to-from>w+8;
        double x=(from+to-w)/2;
        if (!inside) x=right-to>=w+6?to+5:from-w-5;
        p.setPen(inside?pal.text().color():color);
        p.drawText(QRectF(std::max(double(left),x),y,w,step),Qt::AlignCenter,label);
    }

    // Resolve label collisions in favor of the selected node, without moving a boundary.
    QList<QRectF> occupied;
    for (int j=-1;j<n;++j) {
        const int i=j<0?selected_:j;
        if (i<0 || i>=n || (j>=0 && i==selected_) || hits[i].size()!=1) continue;
        const auto ns=hits[i].front().ns;
        const double x=at(ns);
        const auto color=ink(i);
        targets_.prepend({QRectF(x-5,top-5,10,10),i});
        p.setPen(QPen(tint(color,i==selected_?200:115),1,Qt::DashLine));
        p.drawLine(QPointF(x,top),QPointF(x,bottom));
        p.setBrush(color);
        p.setPen(Qt::NoPen);
        p.drawPolygon(QPolygonF{{x-4,double(top)},{x,double(top)-4},{x+4,double(top)},{x,double(top)+4}});
        for (const auto &s:{tags_[i]+"   "+relative(ns)+" μs",tags_[i]}) {
            const int w=fm.horizontalAdvance(s)+6;
            const QRectF label(std::clamp(x-w/2,double(left-3),double(std::max(left,width()-w-2))),
                               0,w,top-3);
            if (std::any_of(occupied.cbegin(),occupied.cend(),[&](const auto &r){return r.intersects(label);}))
                continue;
            occupied.append(label.adjusted(-3,0,3,0));
            targets_.append({label,i});
            p.setPen(color);
            p.drawText(label,Qt::AlignCenter,s);
            break;
        }
    }
}

void FrameTimeline::mousePressEvent(QMouseEvent *e) {
    if (e->button()==Qt::LeftButton && picked) {
        for (const auto &target:std::as_const(targets_)) if (target.first.contains(e->position())) {
            picked(target.second);
            return;
        }
    }
    QWidget::mousePressEvent(e);
}

void FrameTimeline::wheelEvent(QWheelEvent *e) {
    if (!visible_ || visible_>=tags_.size()-1 || !e->angleDelta().y()) return e->ignore();
    first_=std::clamp(first_+(e->angleDelta().y()>0?-1:1),1,int(tags_.size())-visible_);
    update();
    e->accept();
}
} // namespace monitor
