#include "dashboard_canvas.h"

#include <QDragEnterEvent>
#include <QHelpEvent>
#include <QKeyEvent>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QScrollArea>
#include <QScrollBar>
#include <QTextDocument>
#include <QTimer>
#include <QToolButton>
#include <QToolTip>
#include <QVBoxLayout>
#include <optional>

namespace monitor::dash {
namespace {
constexpr int gap = 8, visibleRows = 10;

QString chartObjectName(int index)
{
    // Preserve the built-in three-panel layout's accessibility identifiers.
    if (!index) return "dashboardNetwork";
    if (index==1) return "dashboardCpuLeft";
    if (index==2) return "dashboardCpuRight";
    return QString("dashboardChart%1").arg(index);
}

class ChartAction final : public QToolButton {
    bool remove_ = false, restore_ = false;
public:
    explicit ChartAction(Trend *parent) : QToolButton(parent)
    {
        setCursor(Qt::PointingHandCursor);
        setFixedSize(24,24);
    }
    void configure(int index, bool editing, bool expanded)
    {
        remove_ = editing;
        restore_ = expanded;
        setObjectName(QString(editing ? "dashboardDeleteChart%1" : "dashboardZoom%1").arg(index));
        setToolTip(editing ? "删除图表" : expanded ? "还原布局 (Esc)" : "放大图表");
        setAccessibleName(toolTip());
        update();
    }
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const bool highlight = underMouse() || hasFocus();
        if (highlight) {
            p.setPen(Qt::NoPen);
            p.setBrush(palette().highlight());
            p.drawRoundedRect(rect(),3,3);
        }
        p.setPen(QPen(highlight ? (remove_ ? QColor("#ef6565") : palette().link().color())
                                : palette().placeholderText().color(),1.5));
        if (remove_) {
            p.drawLine(7,7,17,17);
            p.drawLine(17,7,7,17);
        } else {
            p.translate(12,12);
            for (int i=0;i<4;++i) {
                const int a = restore_ ? 2 : 6, b = 8-a;
                p.drawLine(a,b,a,a);
                p.drawLine(b,a,a,a);
                p.rotate(90);
            }
        }
    }
};

class Preview final : public QWidget {
    QString caption_;
    bool valid_ = false;
public:
    explicit Preview(QWidget *parent) : QWidget(parent)
    {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setObjectName("dashboardPreview");
        hide();
    }
    void showArea(QRect area, bool valid, QString caption)
    {
        valid_ = valid;
        caption_ = std::move(caption);
        setGeometry(area);
        raise();
        show();
        update();
    }
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        auto accent = valid_ ? palette().link().color() : QColor("#eb6868");
        p.setPen(QPen(accent,2,Qt::DashLine));
        accent.setAlpha(46);
        p.setBrush(accent);
        p.drawRoundedRect(rect().adjusted(1,1,-1,-1),4,4);
        const int w = std::min(width()-12, fontMetrics().horizontalAdvance(caption_)+24);
        const QRect box((width()-w)/2,(height()-40)/2,w,40);
        p.setPen(palette().mid().color());
        p.setBrush(palette().base());
        p.drawRoundedRect(box,4,4);
        p.setPen(palette().text().color());
        p.drawText(box.adjusted(5,0,-5,0),Qt::AlignCenter|Qt::TextWordWrap,caption_);
    }
};

} // namespace

struct Canvas::Impl final : QWidget {
    Canvas *page;
    QScrollArea *scroll;
    Preview *preview;
    Workspace workspace;
    QList<Trend *> charts;
    QList<ChartAction *> buttons;
    bool editing = false;
    int selected = -1, expanded = -1;
    QPoint savedScroll;
    double pitchX = 1., pitchY = 1.;
    int usedRows = 0;

    // Only one of these gestures is active at a time. Use viewport coordinates
    // for edge scrolling and surface coordinates for the snapped grid delta.
    int moving = -1;
    bool scaling = false;
    QPoint start, pointer;
    std::optional<Source> metric;
    QTimer edgeScroll;

    explicit Impl(Canvas *canvas) : page(canvas), scroll(new QScrollArea(page)), preview(new Preview(this))
    {
        auto *layout = new QVBoxLayout(page);
        layout->setContentsMargins(0,0,0,0);
        layout->addWidget(scroll);
        scroll->setObjectName("dashboardScroll");
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setWidget(this);
        scroll->viewport()->installEventFilter(this);
        setObjectName("dashboardSurface");
        setAcceptDrops(true);
        setFocusPolicy(Qt::StrongFocus);
        setAutoFillBackground(false);
        edgeScroll.setInterval(30);
        connect(&edgeScroll,&QTimer::timeout,this,[this] {
            const int old = scroll->verticalScrollBar()->value();
            scroll->verticalScrollBar()->setValue(old + (pointer.y()<25 ? -13 : 13));
            if (old == scroll->verticalScrollBar()->value()) edgeScroll.stop();
            else showPreview();
        });
    }

    QRect pixels(QRect area) const
    {
        const int x = qRound(area.x()*pitchX), y = qRound(area.y()*pitchY);
        return {x,y,qRound((area.right()+1)*pitchX)-x-gap,qRound((area.bottom()+1)*pitchY)-y-gap};
    }

    QPoint cell(QPoint pos) const
    {
        return {std::clamp(int(pos.x()/pitchX),0,columns-1),
                std::clamp(int(pos.y()/pitchY),0,maxRows-1)};
    }

    int at(QPoint pos) const
    {
        for (int i=0;i<charts.size();++i)
            if (charts.at(i)->geometry().contains(pos)) return i;
        return -1;
    }

    void arrange()
    {
        const auto viewport = scroll->viewport()->size();
        const int w = std::max(viewport.width(), 504), h = std::max(viewport.height(),480);
        pitchX = (w+gap)/double(columns);
        pitchY = (h+gap)/double(visibleRows);
        usedRows = 0;
        for (const auto &chart : std::as_const(workspace.charts))
            usedRows = std::max(usedRows,chart.rect.bottom()+1);
        // A free row of panels below the last chart is always reachable when editing.
        const int rows = expanded>=0 ? visibleRows : std::clamp(usedRows + (editing ? 5 : 0), visibleRows,maxRows);
        resize(w,qRound(rows*pitchY)-gap);
        for (int i=0; i<charts.size(); ++i) {
            auto *chart = charts.at(i);
            chart->setVisible(expanded<0 || expanded==i);
            chart->setGeometry(expanded==i ? rect() : pixels(workspace.charts.at(i).rect));
            auto *button = buttons.at(i);
            button->move(chart->width()-29,5);
            button->configure(i,editing,expanded==i);
        }
        update();
    }

    void zoom(int index)
    {
        if (editing) return;
        auto *x = scroll->horizontalScrollBar(), *y = scroll->verticalScrollBar();
        if (expanded<0) savedScroll = QPoint(x->value(),y->value());
        expanded = expanded<0 ? index : -1;
        arrange();
        if (expanded<0) {
            x->setValue(savedScroll.x());
            y->setValue(savedScroll.y());
        }
        setFocus(Qt::OtherFocusReason);
    }

    void display(const Workspace &ws, const Snapshot &snapshot, bool edit, int current)
    {
        const bool changed = editing!=edit || workspace.name!=ws.name || charts.size()!=ws.charts.size();
        if (changed) {
            stopGesture();
            expanded = -1;
        }
        if (workspace.name!=ws.name) {
            scroll->verticalScrollBar()->setValue(0);
            scroll->horizontalScrollBar()->setValue(0);
        }
        editing = edit;
        selected = current;
        workspace = ws;
        while (charts.size()>ws.charts.size()) {
            buttons.takeLast()->setObjectName({});
            auto *chart = charts.takeLast();
            chart->removeEventFilter(this);
            chart->hide();
            chart->setObjectName({});
            chart->deleteLater();
        }
        while (charts.size()<ws.charts.size()) {
            const int i = int(charts.size());
            auto *chart = new Trend(this);
            chart->setObjectName(chartObjectName(i));
            chart->setProperty("chartIndex",i);
            chart->setMinimumSize(1,1);
            chart->installEventFilter(this);
            charts << chart;
            auto *button = new ChartAction(chart);
            buttons << button;
            connect(button,&QToolButton::clicked,this,[this,i] {
                if (!editing) zoom(i);
                else if (page->removeChart) page->removeChart(i);
            });
        }
        for (int i=0; i<charts.size(); ++i) {
            auto *view = charts.at(i);
            const auto &chart = ws.charts.at(i);
            if (changed) view->unsetCursor();
            auto data = plot(chart,snapshot);
            QStringList descriptions;
            for (const auto &line : std::as_const(data.lines)) descriptions << line.label;
            const bool single = data.lines.size()==1;
            view->setAccessibleName(single ? data.lines.constFirst().origin : chart.title);
            view->setAccessibleDescription(single ? data.reading : descriptions.join("   "));
            view->setProperty("chartTitle",chart.title);
            view->setProperty("windowSeconds",chart.seconds);
            view->setProperty("chartSources",descriptions);
            view->setDashboardStyle(chart.legend, chart.grid, editing, i==selected);
            view->setData(chart.title,data.reading,std::move(data.lines),data.low,data.high,data.unit,chart.seconds);
        }
        arrange();
    }

    void paintEvent(QPaintEvent *e) override
    {
        QPainter p(this);
        p.fillRect(e->rect(),palette().window());
        if (editing) {
            p.setPen(QPen(palette().mid().color(),2));
            for (int row=0; row*pitchY<height(); ++row) {
                for (int col=0; col<columns; ++col)
                    p.drawPoint(qRound(col*pitchX)+2, qRound(row*pitchY)+2);
            }
        }
        p.setPen(palette().placeholderText().color());
        if (charts.isEmpty()) {
            p.drawText(rect(),Qt::AlignCenter, editing ? "从指标库拖入指标，创建第一张图表"
                                                        : "暂无图表，点击「编辑布局」添加指标");
        } else if (editing && usedRows+5<=maxRows) {
            auto zone = pixels(QRect(0,usedRows,columns,5)).adjusted(2,2,-2,-2);
            p.setPen(QPen(palette().mid().color(),1,Qt::DashLine));
            p.drawRoundedRect(zone,4,4);
            p.setPen(palette().placeholderText().color());
            p.drawText(zone,Qt::AlignCenter,"＋   拖入指标新建图表");
        }
    }

    void stopGesture()
    {
        edgeScroll.stop();
        moving = -1;
        metric.reset();
        preview->hide();
    }

    QRect target(QPoint pos) const
    {
        auto area = workspace.charts.at(moving).rect;
        const int dx = qRound((pos.x()-start.x())/pitchX), dy = qRound((pos.y()-start.y())/pitchY);
        if (scaling) {
            area.setWidth(std::clamp(area.width()+dx,minWidth,columns-area.x()));
            area.setHeight(std::clamp(area.height()+dy,minHeight,maxRows-area.y()));
        } else {
            area.moveTo(std::clamp(area.x()+dx,0,columns-area.width()),
                        std::clamp(area.y()+dy,0,maxRows-area.height()));
        }
        return area;
    }

    void showPreview()
    {
        const auto pos = mapFrom(scroll->viewport(),pointer);
        if (moving>=0) {
            const auto area = target(pos);
            const bool valid = fits(workspace, area, moving);
            preview->showArea(pixels(area),valid,
                              valid ? QString("%1 × %2").arg(area.width()).arg(area.height()) : "图表不可重叠");
        } else if (metric) {
            const auto index = at(pos);
            if (index>=0) {
                const auto error = addError(workspace.charts.at(index),*metric);
                preview->showArea(charts.at(index)->geometry(),error.isEmpty(),
                                  error.isEmpty() ? "＋   叠加曲线" : error);
            } else if (const auto area=placement(workspace,cell(pos)); area.isValid()) {
                preview->showArea(pixels(area),true,"＋   新建图表");
            } else {
                preview->showArea(pixels(QRect(0,cell(pos).y(),columns,2)),false,"没有可用位置");
            }
        }
    }

    void dragAt(QPoint pos)
    {
        pointer = mapTo(scroll->viewport(),pos);
        if (pointer.y()<25 || pointer.y()>scroll->viewport()->height()-25) {
            if (!edgeScroll.isActive()) edgeScroll.start();
        } else edgeScroll.stop();
        showPreview();
    }

    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (watched==scroll->viewport()) {
            if (event->type()==QEvent::Resize) arrange();
            return false;
        }
        auto *chart = dynamic_cast<Trend *>(watched);
        if (!chart) return false;
        const int i = chart->property("chartIndex").toInt();
        if (event->type()==QEvent::ToolTip) {
            auto *help = static_cast<QHelpEvent *>(event);
            if (help->pos().y()<34 && moving<0) {
                auto sources = chart->property("chartSources").toStringList();
                sources.prepend(chart->property("chartTitle").toString());
                QToolTip::showText(help->globalPos(),Qt::convertFromPlainText(sources.join("\n")),chart);
                return true;
            }
            return false;
        }
        if (event->type()!=QEvent::MouseButtonPress && event->type()!=QEvent::MouseButtonRelease &&
            event->type()!=QEvent::MouseMove && event->type()!=QEvent::MouseButtonDblClick) return false;

        auto *mouse = static_cast<QMouseEvent *>(event);
        if (!editing) {
            if (event->type()==QEvent::MouseButtonDblClick && mouse->button()==Qt::LeftButton) {
                zoom(i);
                return true;
            }
            return false;
        }
        const auto local = mouse->position().toPoint();
        const auto pos = chart->mapTo(this,local);
        const bool handle = local.y()<34;
        const bool corner = local.x()>chart->width()-18 && local.y()>chart->height()-18;
        if (event->type()==QEvent::MouseMove) {
            if (moving>=0) {
                if (mouse->buttons().testFlag(Qt::LeftButton)) dragAt(pos);
                else stopGesture();
                return true;
            }
            chart->setCursor(corner ? Qt::SizeFDiagCursor : handle ? Qt::SizeAllCursor : Qt::ArrowCursor);
        } else if (event->type()==QEvent::MouseButtonPress && mouse->button()==Qt::LeftButton) {
            setFocus(Qt::MouseFocusReason);
            if (page->selectedChart && selected!=i) {
                page->selectedChart(i);
                if (selected!=i) return true; // Invalid properties can block a selection change.
            }
            if (corner || handle) {
                moving = i;
                scaling = corner;
                start = pos;
            }
            return true;
        } else if (event->type()==QEvent::MouseButtonRelease && mouse->button()==Qt::LeftButton && moving>=0) {
            const int index = moving;
            const auto area = target(pos);
            stopGesture();
            if (area!=workspace.charts.at(index).rect && fits(workspace,area,index) && page->moveChart)
                page->moveChart(index,area);
            return true;
        }
        return false;
    }

    void keyPressEvent(QKeyEvent *e) override
    {
        if (e->key()==Qt::Key_Escape && expanded>=0) zoom(expanded);
        else if (e->key()==Qt::Key_Escape && moving>=0) stopGesture();
        else if (e->key()==Qt::Key_Delete && editing && moving<0 && selected>=0 &&
                 selected<charts.size() && page->removeChart) page->removeChart(selected);
        else QWidget::keyPressEvent(e);
    }

    void dragEnterEvent(QDragEnterEvent *event) override
    {
        Source source;
        if (!editing || !decodeMetric(event->mimeData()->data(mimeType),source)) return;
        metric = std::move(source);
        dragAt(event->position().toPoint());
        event->acceptProposedAction();
    }
    void dragMoveEvent(QDragMoveEvent *event) override
    {
        if (!metric) return;
        dragAt(event->position().toPoint());
        event->acceptProposedAction();
    }
    void dragLeaveEvent(QDragLeaveEvent *) override { stopGesture(); }
    void dropEvent(QDropEvent *event) override
    {
        if (!editing || !metric) return;
        const auto source = *metric;
        const auto pos = event->position().toPoint();
        stopGesture();
        event->acceptProposedAction();
        if (page->dropMetric) page->dropMetric(source,at(pos),cell(pos));
    }
};

Canvas::Canvas(QWidget *parent) : QWidget(parent), ui_(new Impl(this))
{
    setObjectName("dashboardCanvas");
}

void Canvas::display(const Workspace &ws, const Snapshot &snapshot, bool editing, int selected)
{
    ui_->display(ws,snapshot,editing,selected);
}

void Canvas::reveal(int index)
{
    if (index>=0 && index<ui_->charts.size())
        ui_->scroll->ensureWidgetVisible(ui_->charts.at(index),5,5);
}

} // namespace monitor::dash
