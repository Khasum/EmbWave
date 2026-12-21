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
                    double low, double high, QString unit, int windowSeconds)
{
    title_ = std::move(title);
    reading_ = std::move(reading);
    lines_ = std::move(lines);
    unit_ = std::move(unit);
    seconds_ = std::max(1,windowSeconds);
    low_ = low;
    high_ = std::max(high, low + 1e-7);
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
        const int offset = -seconds_+seconds_*i/nx;
        p.drawText(QRectF(x-25,area.bottom()+4,50,19),Qt::AlignCenter,
                   QString::number(offset)+" s");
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

    const bool hover = cursor_ >= 0;
    const double secondsAgo = (1. - cursor_) * seconds_;
    const auto xAt = [&](double age){return area.right()-area.width()*age/seconds_;};
    const auto yAt = [&](double v){return area.bottom()-area.height()*(v-low_)/(high_-low_);};
    QStringList readings;
    p.save();
    p.setClipRect(area.adjusted(-1,-1,1,1));
    for (int j=0; j<lines_.size(); ++j) {
        const auto &s = lines_[j];
        const auto c = ink(s.color,light);
        const int count = int(s.values.size());
        const double period = double(seconds_) / std::max(1,count-1);
        const auto age = [&](int i){return s.ageSeconds + (count - 1 - i) * period;};
        QPainterPath path;
        const QPen stroke(c,1.8,j?Qt::DashLine:Qt::SolidLine);
        int begin=-1;
        for (int i=0; i<=count; ++i) {
            if (i<count && std::isfinite(s.values[i])) {
                const QPointF pt(xAt(age(i)), yAt(s.values[i]));
                if (begin<0) { path.moveTo(pt); begin=i; }
                else path.lineTo(pt);
            } else if (begin>=0) {
                if (!multi) {
                    auto fill=path;
                    fill.lineTo(xAt(age(i-1)),area.bottom());
                    fill.lineTo(xAt(age(begin)),area.bottom());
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
            const int index = count - 1 - qRound((secondsAgo-s.ageSeconds)/period);
            const bool valid=index>=0 && index<count && age(index)<=seconds_ && std::isfinite(s.values[index]);
            if (valid) {
                const double v=s.values[index];
                p.setPen(Qt::white);
                p.setBrush(c);
                p.drawEllipse(QPointF(xAt(age(index)),yAt(v)),3.5,3.5);
                readings << QString::number(v,'g',4)+" "+unit_;
            } else readings << "—";
        }
    }
    p.restore();
    if (hover) {
        const double x=xAt(secondsAgo);
        p.setPen(QPen(secondary,1,Qt::DashLine));
        p.drawLine(QLineF(x,area.top(),x,area.bottom()));
        const int w = 138, h = 26+19*readings.size();
        const int left = std::clamp(int(x+w+12<area.right() ? x+9 : x-w-9),4,width()-w-4);
        const int top = std::min(int(area.top()+4),height()-h-4);
        p.setBrush(palette().window());
        p.setPen(border);
        p.drawRoundedRect(left,top,w,h,4,4);
        p.setPen(palette().color(QPalette::Text));
        p.drawText(left+11,top+17,QString::number(-secondsAgo,'f',1)+" s");
        for (int i=0; i<readings.size(); ++i) {
            p.setPen(ink(lines_[i].color,light));
            p.drawText(left+11,top+36+i*19,readings[i]);
        }
    }
}

void Trend::shareCursor(double fraction) {
    // Each chart can have its own width and source period. Share only the time
    // coordinate, then read the nearest real sample on each line.
    for (auto *widget : window()->findChildren<QWidget *>()) {
        if (auto *chart = dynamic_cast<Trend *>(widget); chart && !chart->isWindow()) {
            const auto delta = seconds_*(1.-fraction);
            chart->cursor_ = fraction>=0 && chart->isVisible() ? 1.-delta/chart->seconds_ : -1.;
            chart->update();
        }
    }
}
void Trend::mouseMoveEvent(QMouseEvent *e) {
    const auto area = plotRect(this,lines_.size()>1);
    shareCursor(area.contains(e->position()) ? (e->position().x()-area.left())/area.width() : -1.);
}
void Trend::leaveEvent(QEvent *) {
    shareCursor(-1.);
}
} // namespace monitor
