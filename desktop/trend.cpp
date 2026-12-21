#include "widgets.h"

#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <cmath>
#include <algorithm>

namespace monitor {
namespace {
QColor ink(QColor c, bool light) { return light ? c.darker(145) : c; }
QRectF plotRect(const QWidget *w, bool legend) {
    return QRectF(w->rect()).adjusted(57, legend && w->width() < 760 ? 61 : 42, -22, -27);
}
}

Trend::Trend(QWidget *parent) : QWidget(parent)
{
    setMinimumSize(215, 114);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setMouseTracking(true);
}

void Trend::setData(QString title, QString reading, QList<Series> lines,
                    double low, double high, QString unit)
{
    title_ = std::move(title);
    reading_ = std::move(reading);
    lines_ = std::move(lines);
    unit_ = std::move(unit);
    low_ = low;
    high_ = std::max(high, low + 0.001);
    update();
}

void Trend::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const bool light = palette().color(QPalette::Window).lightness() > 128;
    const QColor border(light ? "#cad5e0" : "#324255");
    const QColor secondary(light ? "#546271" : "#adbccf");
    const auto body = QRectF(rect()).adjusted(.5, .5, -.5, -.5);
    const bool multi = lines_.size() > 1;
    const QRectF area = plotRect(this, multi);
    p.setPen(border);
    p.setBrush(palette().base());
    p.drawRoundedRect(body, 4, 4);

    QFont textFont = font();
    textFont.setPixelSize(14);
    textFont.setWeight(QFont::DemiBold);
    p.setFont(textFont);
    const int readWidth = p.fontMetrics().horizontalAdvance(reading_) + 25;
    p.setPen(palette().color(QPalette::Text));
    int titleWidth = width() - 16 - readWidth;
    if (multi && width() >= 760) titleWidth = 185;
    p.drawText(QRect(12, 0, titleWidth, 34), Qt::AlignVCenter,
               p.fontMetrics().elidedText(title_, Qt::ElideRight, titleWidth));
    if (!multi && !lines_.isEmpty()) {
        p.setPen(ink(lines_.first().color, light));
        p.drawText(QRect(5, 0, width()-17, 34), Qt::AlignVCenter | Qt::AlignRight, reading_);
    }

    textFont.setWeight(QFont::Normal);
    textFont.setPixelSize(12);
    p.setFont(textFont);
    if (multi) {
        int x = width() < 760 ? 14 : 205;
        const int y = width() < 760 ? 41 : 17;
        const int pitch = (width() - x - 6) / int(lines_.size());
        for (int i=0; i<lines_.size(); ++i) {
            p.setPen(QPen(ink(lines_[i].color, light), 2, i ? Qt::DashLine : Qt::SolidLine));
            p.drawLine(x, y, x+21, y);
            p.setPen(palette().color(QPalette::Text));
            p.drawText(QRect(x+27, y-11, pitch-32, 22), Qt::AlignVCenter,
                       p.fontMetrics().elidedText(lines_[i].label, Qt::ElideRight, pitch-32));
            x += pitch;
        }
    }

    p.fillRect(area, light ? QColor("#fafcff") : QColor("#0b151f"));
    const int nx = area.width() < 395 ? 3 : 6;
    const int ny = area.height() < 93 ? 2 : 4;
    for (int i=0; i<=nx; ++i) {
        const double x = area.left()+area.width()*i/nx;
        p.setPen(border);
        p.drawLine(QLineF(x,area.top(),x,area.bottom()));
        p.setPen(secondary);
        p.drawText(QRectF(x-22,area.bottom()+4,44,19),Qt::AlignCenter,
                   QString::number(-60+60*i/nx)+" s");
    }
    for (int i=0; i<=ny; ++i) {
        const double y=area.bottom()-area.height()*i/ny;
        p.setPen(border);
        p.drawLine(QLineF(area.left(),y,area.right(),y));
        const double value = low_+(high_-low_)*i/ny;
        const auto label = QString::number(value,'g',4) + (unit_=="%" ? "%" : "");
        p.setPen(secondary);
        p.drawText(QRectF(1,y-9,area.left()-8,18),Qt::AlignRight|Qt::AlignVCenter,label);
    }

    const double fraction = std::clamp((cursor_-area.left()) / area.width(),0.,1.);
    const int index = qRound(fraction*60);
    const bool hover = cursor_ >= area.left() && cursor_ <= area.right();
    const auto xAt = [&](int i){return area.left()+area.width()*i/60.;};
    const auto yAt = [&](double v){return area.bottom()-area.height()*(v-low_)/(high_-low_);};
    QStringList readings;
    p.save();
    p.setClipRect(area.adjusted(-1,-1,1,1));
    for (int j=0; j<lines_.size(); ++j) {
        const auto &s = lines_[j];
        const auto c = ink(s.color,light);
        const int first = 61-int(s.values.size());
        QPainterPath path;
        const QPen stroke(c,1.8,j?Qt::DashLine:Qt::SolidLine);
        int begin=-1;
        for (int i=std::max(first,0); i<=61; ++i) {
            if (i<61 && std::isfinite(s.values[i-first])) {
                const QPointF pt(xAt(i), yAt(s.values[i-first]));
                if (begin<0) { path.moveTo(pt); begin=i; }
                else path.lineTo(pt);
            } else if (begin>=0) {
                if (!multi) {
                    auto fill=path;
                    fill.lineTo(xAt(i-1),area.bottom());
                    fill.lineTo(xAt(begin),area.bottom());
                    QColor shade=c;
                    shade.setAlpha(38);
                    p.fillPath(fill,shade);
                }
                if (begin==i-1) { p.setPen(QPen(c,3)); p.drawPoint(path.currentPosition()); }
                else p.strokePath(path,stroke);
                path.clear();
                begin=-1;
            }
        }
        if (hover) {
            const bool valid=index>=first && std::isfinite(s.values[index-first]);
            if (valid) {
                const double v=s.values[index-first];
                p.setPen(Qt::white);
                p.setBrush(c);
                p.drawEllipse(QPointF(xAt(index),yAt(v)),3.5,3.5);
                readings << QString::number(v,'f',1)+" "+unit_;
            } else readings << "—";
        }
    }
    p.restore();
    if (hover) {
        const double x=xAt(index);
        p.setPen(QPen(secondary,1,Qt::DashLine));
        p.drawLine(QLineF(x,area.top(),x,area.bottom()));
        const int w = 122, h = 26+19*readings.size();
        const int left = x+w+12<area.right() ? x+9 : x-w-9;
        const int top = area.top()+4;
        p.setBrush(palette().window());
        p.setPen(border);
        p.drawRoundedRect(left,top,w,h,4,4);
        p.setPen(palette().color(QPalette::Text));
        p.drawText(left+11,top+17,QString::number(index-60)+" s");
        for (int i=0; i<readings.size(); ++i) {
            p.setPen(ink(lines_[i].color,light));
            p.drawText(left+11,top+36+i*19,readings[i]);
        }
    }
}

void Trend::mouseMoveEvent(QMouseEvent *e) {
    cursor_ = e->position().x();
    update();
}
void Trend::leaveEvent(QEvent *) {
    cursor_ = -1;
    update();
}
} // namespace monitor
