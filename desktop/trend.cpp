#include "widgets.h"

#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <cmath>
#include <algorithm>

namespace monitor {
namespace {
QColor ink(QColor c, bool light) {
    if (light) return c.darker(145);
    if (c.lightness()<66) c.setHsl(c.hslHue(), c.hslSaturation(), 125);
    return c;
}
Qt::PenStyle lineStyle(int index) {
    constexpr Qt::PenStyle styles[]{Qt::SolidLine, Qt::DashLine, Qt::DotLine,
                                   Qt::DashDotLine, Qt::DashDotDotLine};
    return styles[index % std::size(styles)];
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

void Trend::setDashboardStyle(bool legend, bool grid, bool editing, bool selected)
{
    dashboard_ = true;
    legend_ = legend;
    grid_ = grid;
    editing_ = editing;
    selected_ = selected;
    update();
}

int Trend::legendRows() const
{
    if (!legend_ || lines_.isEmpty()) return 0;
    const int count = int(lines_.size());
    if (count == 1) return lines_.first().origin.isEmpty() || lines_.first().origin == title_ ? 0 : 1;
    if (width() >= 225 + count*285) return 0;
    // Leave room for the plot even at the minimum grid size. The entire
    // source list remains available via the header's tooltip.
    const int perRow = std::max(1, (width()-16)/235);
    const int maxRows = std::clamp((height()-103)/18,1,3);
    return std::min(maxRows, (count+perRow-1)/perRow);
}

QRectF Trend::plotRect() const
{
    if (!dashboard_)
        return QRectF(rect()).adjusted(57, lines_.size()>1 && width()<760 ? 61 : 42, -22, -27);
    const bool compact = width()<335;
    return QRectF(rect()).adjusted(compact ? 51 : 57, 42+legendRows()*18, -22, -27);
}

void Trend::drawHeader(QPainter &p, bool light) const
{
    const auto text = palette().color(QPalette::Text);
    const auto muted = palette().color(QPalette::PlaceholderText);
    const auto link = palette().color(QPalette::Link);
    const int rows = legendRows();
    const bool single = lines_.size()==1;
    const bool inlineLabels = legend_ && lines_.size()>1 && !rows;
    const int left = editing_ ? 27 : 12, right = width()-34;
    if (editing_) {
        p.setPen(QPen(selected_ ? link : muted,2,Qt::SolidLine,Qt::RoundCap));
        for (int y : {12,17,22})
            for (int x : {11,16}) p.drawPoint(x,y);
    }
    QFont f = font();
    const int titleSize = width()<250 ? 12 : width()<335 ? 14 : 15;
    f.setPixelSize(titleSize);
    f.setWeight(QFont::DemiBold);
    p.setFont(f);
    const int available = right-left;
    const int valueSize = titleSize+(width()<280 ? 0 : width()<400 ? 1 : 3);
    f.setPixelSize(valueSize);
    const int valueWidth = single ? std::min(QFontMetrics(f).horizontalAdvance(reading_)+6,
                                             available*2/3) : 0;
    const bool stacked = single && rows && available-valueWidth<72;
    const int titleWidth = inlineLabels ? 169 : available-(stacked ? 0 : valueWidth)-4;
    p.setPen(text);
    const bool dense = !single && (!legend_ || (rows && (width()-16)*rows<lines_.size()*110));
    const auto title = dense && !unit_.isEmpty() ? title_+"  "+unit_ : title_;
    p.drawText(QRect(left,0,titleWidth,34), Qt::AlignVCenter,
               p.fontMetrics().elidedText(title,Qt::ElideRight,titleWidth));
    if (single && !stacked) {
        p.setFont(f);
        p.setPen(ink(lines_.first().color,light));
        p.drawText(QRect(right-valueWidth,0,valueWidth,34),Qt::AlignVCenter|Qt::AlignRight,
                   p.fontMetrics().elidedText(reading_,Qt::ElideRight,valueWidth));
    }
    f.setWeight(QFont::Normal);
    f.setPixelSize(12);
    p.setFont(f);
    if (legend_ && (inlineLabels || rows)) {
        const int count = int(lines_.size());
        const int cols = rows ? (count+rows-1)/rows : count;
        const int begin = inlineLabels ? left+174 : 11;
        const int pitch = ((inlineLabels ? right : width()-6)-begin)/cols;
        p.save();
        if (pitch<80) {
            f.setPixelSize(11);
            p.setFont(f);
        }
        for (int i=0; i<count; ++i) {
            const int x = begin + i%cols*pitch;
            const int y = inlineLabels ? 17 : 41 + i/cols*18;
            const auto &s = lines_.at(i);
            const int dash = pitch<70 ? 6 : pitch<110 ? 10 : 19;
            p.setPen(QPen(ink(s.color,light),2,lineStyle(i)));
            p.drawLine(x,y,x+dash,y);
            p.setPen(single ? muted : text);
            const int span = pitch-dash-9;
            auto label = single && !stacked ? s.origin : s.label;
            // A narrow legend should sacrifice the middle of the name before
            // sacrificing the number. Keep the source and unit on hover.
            if ((!single || stacked) && p.fontMetrics().horizontalAdvance(label)>span) {
                auto value = s.label.mid(s.origin.size()).trimmed();
                const int room = span - p.fontMetrics().horizontalAdvance(value) - 6;
                if (room>=22)
                    label = p.fontMetrics().elidedText(s.origin,Qt::ElideMiddle,room)+"  "+value;
                else {
                    if (dense && !unit_.isEmpty() && value.endsWith(unit_))
                        value = value.chopped(unit_.size()).trimmed();
                    // Never elide the middle of a number into a different
                    // apparent value. The exact reading is on the tooltip.
                    label = p.fontMetrics().horizontalAdvance(value)>span ? QString("…") : value;
                }
            }
            p.drawText(QRect(x+dash+6,y-9,span,18),Qt::AlignVCenter,
                       p.fontMetrics().elidedText(label,Qt::ElideMiddle,span));
        }
        p.restore();
    }
    p.setPen(QPen(palette().mid().color(),1));
    p.drawLine(1,33+rows*18,width()-2,33+rows*18);
    if (editing_) {
        p.setPen(QPen(selected_ ? link : muted,1.5));
        for (const int offset : {8,12})
            p.drawLine(width()-offset,height()-4,width()-4,height()-offset);
        if (selected_) {
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(link,2));
            p.drawRoundedRect(rect().adjusted(1,1,-1,-1),4,4);
            for (const int x : {0,width()-6})
                for (const int y : {0,height()-6}) p.fillRect(x,y,6,6,link);
        }
    }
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
    const QRectF area = plotRect();
    p.setPen(border);
    p.setBrush(palette().base());
    p.drawRoundedRect(body, 4, 4);

    if (dashboard_) {
        drawHeader(p,light);
    } else {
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
    }
    p.fillRect(area, light ? QColor("#fafcff") : QColor("#0b151f"));
    // Tick captions should denote the actual time at that x coordinate.
    const int nx = seconds_==10 ? (area.width()<240 ? 2 : 5) : area.width()<165 ? 2 : area.width()<395 ? 3 : 6;
    const int ny = area.height() < 93 ? 2 : 4;
    for (int i=0; i<=nx; ++i) {
        const double x = area.left()+area.width()*i/nx;
        p.setPen(border);
        if (grid_) p.drawLine(QLineF(x,area.top(),x,area.bottom()));
        p.setPen(secondary);
        const int offset = -seconds_+seconds_*i/nx;
        p.drawText(QRectF(x-25,area.bottom()+4,50,19),Qt::AlignCenter,
                   QString::number(offset)+" s");
    }
    for (int i=0; i<=ny; ++i) {
        const double y=area.bottom()-area.height()*i/ny;
        p.setPen(border);
        if (grid_) p.drawLine(QLineF(area.left(),y,area.right(),y));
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
        const QPen stroke(c,1.8,lineStyle(j));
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
        const int count = int(readings.size());
        const int w = std::min(width()-8, dashboard_ && multi ? 268 : 138);
        const int rowHeight = std::min(19,(height()-34)/std::max(1,count));
        const int h = 26 + rowHeight*count;
        const int left = std::clamp(int(x+w+12<area.right() ? x+9 : x-w-9),4,width()-w-4);
        const int top = std::max(4,std::min(int(area.top()+4),height()-h-4));
        p.setBrush(palette().window());
        p.setPen(border);
        p.drawRoundedRect(left,top,w,h,4,4);
        p.setPen(palette().color(QPalette::Text));
        p.drawText(left+11,top+17,QString::number(-secondsAgo,'f',1)+" s");
        for (int i=0; i<count; ++i) {
            const int y = top+22+i*rowHeight;
            if (dashboard_ && multi) {
                p.setPen(palette().text().color());
                const int span = w - 28 - p.fontMetrics().horizontalAdvance(readings[i]);
                p.drawText(QRect(left+10,y,span,rowHeight),Qt::AlignVCenter,
                           p.fontMetrics().elidedText(lines_[i].origin,Qt::ElideMiddle,span));
            }
            p.setPen(ink(lines_[i].color,light));
            const int align = dashboard_ && multi ? Qt::AlignRight : Qt::AlignLeft;
            p.drawText(QRect(left+10,y,w-20,rowHeight),align|Qt::AlignVCenter,readings[i]);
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
    const auto area = plotRect();
    shareCursor(area.contains(e->position()) ? (e->position().x()-area.left())/area.width() : -1.);
}
void Trend::leaveEvent(QEvent *) {
    shareCursor(-1.);
}
} // namespace monitor
