#include "watch_chart.h"

#include <QMouseEvent>
#include <QWheelEvent>
#include <QPainter>
#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace monitor {
namespace {
using Samples = QVector<WatchPoint>;
using Iterator = Samples::const_iterator;

Iterator atOrAfter(const Samples &samples, qint64 us)
{
    return std::lower_bound(samples.begin(), samples.end(), us,
                            [](const WatchPoint &p, qint64 t) { return p.us < t; });
}

// Compute offsets before rounding to double. Flipping the sign bit maps
// signed integers to an ordered unsigned domain, so even INT64_MIN to
// INT64_MAX has a representable distance. Never subtract rounded doubles.
Samples relativeIntegers(Iterator first, Iterator last)
{
    const bool signedRange=std::any_of(first,last,[](const WatchPoint &p){
        return std::isfinite(p.value) && p.value<0;
    });
    Samples result;
    result.reserve(last-first);
    quint64 base=0;
    bool haveBase=false;
    for (auto it=first;it!=last;++it) {
        if (!std::isfinite(it->value)) {
            result.append(*it);
            continue;
        }
        bool ok=false;
        const auto n=signedRange ? (quint64(it->exact.toLongLong(&ok))^(quint64{1}<<63))
                                 : it->exact.toULongLong(&ok);
        if (!ok) return {};
        if (!haveBase) {
            base=n;
            haveBase=true;
        }
        const double offset=n>=base ? double(n-base) : -double(base-n);
        result.append({it->us,offset,it->exact});
    }
    return result;
}

struct Scale {
    double low = std::numeric_limits<double>::infinity();
    double high = -std::numeric_limits<double>::infinity();
    QRectF band;
    QString base;

    void include(double value)
    {
        if (std::isfinite(value)) {
            low = std::min(low,value);
            high = std::max(high,value);
        }
    }

    double y(double value) const
    {
        if (low == high) return band.center().y();
        // Two finite, opposite-signed endpoints may overflow on subtraction.
        const double ratio = std::isfinite(high-low) ? (value-low)/(high-low)
            : (value/2-low/2)/(high/2-low/2);
        const double margin = std::max(7.,band.height()*.08);
        return band.bottom()-margin-ratio*(band.height()-2*margin);
    }
};

double tickStep(double minimum)
{
    if (!(minimum > 0) || !std::isfinite(minimum)) return 0;
    const double unit = std::pow(10.,std::floor(std::log10(minimum)));
    for (double n : {1.,2.,2.5,5.,10.})
        if (n*unit >= minimum) return n*unit;
    return 0;
}

QList<double> ticks(const Scale &s)
{
    if (s.low > s.high) return {};
    if (s.low == s.high) return {s.low};
    const int count = std::clamp(int(s.band.height()/40),1,10);
    const double step = std::max(s.base.isEmpty() ? 0. : 1.,tickStep((s.high-s.low)/count));
    QList<double> values;
    if (count > 1 && step > 0 && std::isfinite(step)) {
        const double start = std::ceil(s.low/step);
        for (int i=0; i<=count; ++i) {
            const double v = (start+i)*step;
            if (v >= s.low && v <= s.high && (values.isEmpty() || v > values.last()))
                values.append(v);
        }
    }
    if (values.size()>=2) return values;
    if (s.low<0 && s.high>0 && s.y(s.low)-s.y(0)>=18 && s.y(0)-s.y(s.high)>=18)
        return {s.low,0.,s.high};
    return {s.low,s.high};
}

QString relativeTime(qint64 age, bool millis)
{
    return QString::number(-double(age)/(millis ? 1000 : 1000000),'g',8)+(millis ? " ms" : " s");
}

struct Axis {
    QRectF rect;
    qint64 now, span;

    double x(qint64 time) const { return rect.right()-double(now-time)/span*rect.width(); }
    qint64 timeAt(double x) const { return now-qRound64((rect.right()-x)/rect.width()*span); }
};

// Bin by physical pixel, retaining each bin's first, extrema and last in
// original sample order. Narrow transients survive even at long time spans.
void drawTrace(QPainter &p, Iterator first, Iterator last, const Axis &axis, const Scale &s, QColor color)
{
    const double density = p.device()->devicePixelRatioF();
    p.setPen(QPen(color,1.7,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));
    QPolygonF line;
    line.reserve(std::min<qsizetype>(last-first,4*int(axis.rect.width()*density)));
    auto flush = [&] {
        if (line.size()==1) {
            p.setBrush(color);
            p.drawEllipse(line.first(),2.1,2.1);
        } else if (!line.isEmpty()) p.drawPolyline(line);
        line.clear();
    };
    for (auto it=first; it!=last;) {
        if (!std::isfinite(it->value)) {
            flush();
            ++it;
            continue;
        }
        const int pixel = int(axis.x(it->us)*density);
        auto begin=it, low=it, high=it;
        while (++it!=last && std::isfinite(it->value) && int(axis.x(it->us)*density)==pixel) {
            if (it->value < low->value) low=it;
            if (it->value > high->value) high=it;
        }
        auto add = [&](Iterator pt) { line.append(QPointF(axis.x(pt->us),s.y(pt->value))); };
        add(begin);
        if (high < low) std::swap(low,high);
        if (low != begin && low != it-1) add(low);
        if (high != begin && high != low && high != it-1) add(high);
        if (it-1 != begin) add(it-1);
    }
    if (!line.isEmpty()) {
        p.setBrush(color);
        p.drawEllipse(line.last(),1.6,1.6);
    }
    flush();
}

qint64 cursorTime(const QList<WatchTrace> &traces, const Axis &axis, QPointF mouse)
{
    if (!axis.rect.contains(mouse)) return -1;
    const auto wanted = axis.timeAt(mouse.x());
    qint64 best = -1;
    for (const auto &trace : traces) {
        const auto &samples = trace.points;
        if (samples.isEmpty() || mouse.x()<axis.x(samples.first().us)-1 ||
            mouse.x()>axis.x(samples.last().us)+1) continue;
        auto it = atOrAfter(samples,wanted);
        auto consider = [&](qint64 t) {
            if (t>=axis.now-axis.span && (best<0 || std::abs(t-wanted)<std::abs(best-wanted)))
                best=t;
        };
        if (it!=samples.end()) consider(it->us);
        if (it!=samples.begin()) consider((it-1)->us);
    }
    return best;
}

} // namespace

WatchChart::WatchChart(QWidget *parent) : QWidget(parent)
{
    setObjectName("watchChart");
    setAccessibleName("变量波形");
    setMinimumSize(278,244);
    setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Expanding);
    setMouseTracking(true);
    setCursor(Qt::CrossCursor);
}

void WatchChart::setData(const QList<WatchTrace> &traces, int windowMs)
{
    traces_=traces;
    windowMs_=std::max(1,windowMs);
    update();
}

void WatchChart::setStacked(bool stacked)
{
    stacked_=stacked;
    update();
}

void WatchChart::mouseMoveEvent(QMouseEvent *event)
{
    mouse_=event->position();
    if (selectTime && event->buttons() && (event->buttons() & (Qt::LeftButton|Qt::RightButton)))
        mousePressEvent(event);
    update();
}

void WatchChart::setViewport(qint64 endUs, qint64 a, qint64 b) {
    endUs_=endUs;
    cursors_[0]=a;
    cursors_[1]=b;
    update();
}

void WatchChart::mousePressEvent(QMouseEvent *e) {
    if (!selectTime || !endUs_) return QWidget::mousePressEvent(e);
    const Axis axis{QRectF(rect()).adjusted(81,9,-23,-30),endUs_,qint64(windowMs_)*1000};
    if (axis.rect.contains(e->position()))
        selectTime(axis.timeAt(e->position().x()),(e->buttons()&Qt::RightButton) || (e->modifiers()&Qt::ShiftModifier));
}

void WatchChart::wheelEvent(QWheelEvent *event) {
    if (!zoom || !event->angleDelta().y()) return QWidget::wheelEvent(event);
    zoom(event->angleDelta().y()>0?-1:1);
    event->accept();
}

void WatchChart::leaveEvent(QEvent *)
{
    mouse_={-1,-1};
    update();
}

void WatchChart::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    const auto pal=palette();
    const bool light=pal.window().color().lightness()>128;
    const QColor rule=pal.mid().color(), text=pal.text().color(), muted=pal.placeholderText().color();
    QColor grid=rule, minor=rule;
    grid.setAlpha(150);
    minor.setAlpha(68);
    const auto ink = [&](int i) {
        const auto color=traces_.at(i).color;
        return light ? color.darker(140) : color;
    };
    QFont f=font();
    f.setPixelSize(12);
    p.setFont(f);
    p.setPen(rule);
    p.setBrush(pal.base());
    p.drawRoundedRect(rect().adjusted(0,0,-1,-1),4,4);

    const int count=int(traces_.size());
    const int rows=stacked_ ? std::max(1,count) : 1;
    const auto bandOf = [&](int i) { return stacked_ ? i : 0; };
    Axis axis{QRectF(rect()).adjusted(81,9,-23,-30),0,qint64(windowMs_)*1000};
    for (const auto &t : std::as_const(traces_))
        if (!t.points.isEmpty()) axis.now=std::max(axis.now,t.points.last().us);
    if (endUs_) axis.now=endUs_;

    auto &area=axis.rect;
    auto displayed=traces_;
    QVector<Scale> scales(rows);
    QVector<Iterator> start;
    bool shifted=false, approximate=false;
    for (int i=0;i<count;++i) {
        const auto &raw=traces_.at(i).points;
        auto begin=atOrAfter(raw,axis.now-axis.span);
        auto &s=scales[bandOf(i)];
        // 2^53+1 rounds to 2^53, so include the boundary itself.
        const auto large=[](const WatchPoint &pt){
            return !pt.exact.isEmpty() && std::isfinite(pt.value) && std::abs(pt.value)>=0x1p53;
        };
        if (std::any_of(begin,raw.cend(),large)) {
            // Different offsets cannot share a single absolute axis.
            auto relative=stacked_ || count==1 ? relativeIntegers(begin,raw.cend()) : Samples{};
            if (!relative.isEmpty()) {
                shifted=true;
                s.base=std::find_if(begin,raw.cend(),[](const WatchPoint &pt){
                    return std::isfinite(pt.value);
                })->exact;
                displayed[i].points=std::move(relative);
                begin=displayed.at(i).points.cbegin();
            } else approximate=true;
        }
        start.append(begin);
        const auto end=displayed.at(i).points.cend();
        for (auto it=begin; it!=end; ++it) s.include(it->value);
    }
    const bool compact=area.height()/rows<56 || area.width()<232;
    if (approximate || (shifted && compact)) {
        p.setPen(muted);
        const auto hint=approximate ? QString("大整数按近似值绘制 · 游标为原值") :
            rows==1 ? "Δ 基准  "+scales.first().base : QString("Δ 以各轨首个可见有效值为基准");
        p.drawText(QRect(12,4,width()-24,18),Qt::AlignVCenter,hint);
        area.adjust(0,18,0,0);
    }
    const double pitch=area.height()/rows;
    p.fillRect(area,light ? QColor("#f8fbfe") : QColor("#0b151f"));
    const bool millis=windowMs_<=2000;
    const qint64 step=std::max<qint64>(1,qRound64(tickStep(axis.span*76./area.width())));
    for (qint64 age=0; age<=axis.span; age+=step) {
        const double x=axis.x(axis.now-age);
        p.setPen(muted);
        p.drawText(QRectF(x-38,area.bottom()+4,76,20),Qt::AlignCenter,relativeTime(age,millis));
        for (int i=0;i<5;++i) {
            const auto tick=axis.x(axis.now-age-i*step/5);
            if (tick<area.left()) break;
            p.setPen(i ? minor : grid);
            p.drawLine(QLineF(tick,area.top(),tick,area.bottom()));
        }
    }

    if (pitch<40) {
        f.setPixelSize(10);
        p.setFont(f);
    }
    for (int row=0;row<rows;++row) {
        auto &s=scales[row];
        s.band=QRectF(area.left(),area.top()+pitch*row,area.width(),pitch);
        if (rows>1) p.fillRect(QRectF(6,s.band.top()+4,3,pitch-8),ink(row));
        p.setPen(rule);
        p.drawLine(QLineF(s.band.topLeft(),s.band.topRight()));
        if (!s.base.isEmpty() && !compact) {
            p.setPen(muted);
            p.drawText(QRectF(s.band.left()+7,s.band.top()+1,s.band.width()-12,17),
                       Qt::AlignVCenter,"Δ 基准  "+s.base);
            s.band.adjust(0,17,0,0);
        }
        const auto labels=ticks(s);
        // For a small ripple around a large offset, label changes relative
        // to the first tick rather than printing identical rounded labels.
        const bool delta=labels.size()>1 && s.high-s.low<std::abs(s.low)*.001;
        for (double v : labels) {
            const double y=s.y(v);
            p.setPen(v==0 ? rule : grid);
            p.drawLine(QLineF(area.left(),y,area.right(),y));
            p.setPen(muted);
            const auto label=!s.base.isEmpty() ? "Δ"+QString::number(v,'g',3) :
                delta && v!=labels.first() ? "Δ"+QString::number(v-labels.first(),'g',3) :
                QString::number(v,'g',4);
            p.drawText(QRectF(9,y-9,area.left()-16,18),Qt::AlignVCenter|Qt::AlignRight,label);
        }
    }
    p.setPen(rule);
    p.setBrush(Qt::NoBrush);
    p.drawRect(area);
    f.setPixelSize(12);
    p.setFont(f);
    if (std::none_of(scales.cbegin(),scales.cend(),[](const Scale &s){return s.low<=s.high;})) {
        p.setPen(muted);
        p.drawText(area,Qt::AlignCenter,count ? "等待有效采样" : "选择变量以查看波形");
        return;
    }

    p.setRenderHint(QPainter::Antialiasing);
    for (int i=0;i<count;++i)
        drawTrace(p,start.at(i),displayed.at(i).points.cend(),axis,scales.at(bandOf(i)),ink(i));

    for (int i=0;i<2;++i) {
        const auto t=cursors_[i];
        if (t<0 || t<axis.now-axis.span || t>axis.now) continue;
        const double x=axis.x(t);
        const QColor c=i?QColor("#ea9f34"):pal.link().color();
        p.setPen(QPen(c,1.5,Qt::DashLine));
        p.drawLine(QLineF(x,area.top(),x,area.bottom()));
        p.fillRect(QRectF(x-9,area.top(),18,18),c);
        p.setPen(Qt::black);
        p.drawText(QRectF(x-9,area.top(),18,18),Qt::AlignCenter,i?"B":"A");
    }
    const auto time=cursorTime(displayed,axis,mouse_);
    if (time<0) return;
    const double x=axis.x(time);
    p.setPen(QPen(muted,1,Qt::DashLine));
    p.drawLine(QLineF(x,area.top(),x,area.bottom()));
    QStringList readings;
    int widest=0;
    for (int i=0;i<count;++i) {
        const auto &points=displayed.at(i).points;
        const auto it=atOrAfter(points,time);
        if (it!=points.end() && it->us==time && std::isfinite(it->value)) {
            p.setBrush(ink(i));
            p.setPen(QPen(pal.base().color(),1.5));
            p.drawEllipse(QPointF(x,scales.at(bandOf(i)).y(it->value)),4.,4.);
            readings.append(it->exact.isEmpty() ? QString::number(it->value,'g',15) : it->exact);
        } else readings.append("—");
        widest=std::max(widest,p.fontMetrics().horizontalAdvance(readings.last()));
    }

    const int w=std::min({std::max(210,widest+168),width()-12,300});
    const int h=32+count*21;
    const int left=std::clamp(x+w+16<width() ? int(x)+10 : int(x)-w-10,6,width()-w-6);
    const int top=16;
    p.setPen(rule);
    p.setBrush(pal.base());
    p.drawRoundedRect(left,top,w,h,4,4);
    p.setPen(muted);
    p.drawText(QRect(left+10,top+3,w-20,22),Qt::AlignVCenter,
               "游标    "+relativeTime(axis.now-time,millis));
    p.setPen(rule);
    p.drawLine(left,top+26,left+w,top+26);
    for (int i=0;i<count;++i) {
        const int y=top+28+i*21;
        p.fillRect(left+10,y+7,7,7,ink(i));
        p.setPen(text);
        const int room=w-44-widest;
        p.drawText(QRect(left+24,y,room,21),Qt::AlignVCenter,
                   p.fontMetrics().elidedText(traces_.at(i).name,Qt::ElideMiddle,room));
        p.setPen(ink(i));
        p.drawText(QRect(left+24,y,w-34,21),Qt::AlignRight|Qt::AlignVCenter,readings.at(i));
    }
}

} // namespace monitor
