#pragma once

#include "widgets.h"
#include <QRect>

namespace monitor::dash {

inline constexpr int columns = 12, minWidth = 4, minHeight = 3, maxRows = 240;
inline constexpr int maxCharts = 48, maxLines = 6, maxWorkspaces = 64;
inline constexpr auto mimeType = "application/x-embwave-metric";

enum class Kind { Tx, Rx, Cpu, Core, Memory, ProcessCpu, Rss, Threads };
struct Source {
    Kind kind = Kind::Cpu;
    QString device; // Device::dashboardId, stable within a local profile
    QString alias; // display hint when the device is absent
    QString object; // interface, core or process name
    ProcessKey process;
    QString path;
    bool collector = false; // special role used by built-in live workspaces
    QColor color = teal;
    bool operator==(const Source &) const = default;
};
struct Chart {
    QString title;
    QRect rect; // zero-based column, row, width and height
    QList<Source> sources;
    int seconds = 60;
    bool legend = true, grid = true, automatic = true;
    double low = 0, high = 100;
    QString unit; // network only: empty = auto, MB/s or Mbit/s
    bool operator==(const Chart &) const = default;
};
struct Workspace {
    QString name;
    QList<Chart> charts;
    bool operator==(const Workspace &) const = default;
};
struct Book {
    QList<Workspace> workspaces;
    int active = 0;
    bool operator==(const Book &) const = default;
};
struct Plot {
    QList<Series> lines; // label includes object, device, value/status
    QString reading, unit;
    double low = 0, high = 100;
};
bool processKind(Kind kind);
QString deviceId(const Device &device);
QByteArray encodeMetric(const Source &source);
bool decodeMetric(const QByteArray &bytes, Source &source);
bool networkKind(Kind kind);
bool sameSource(const Source &a, const Source &b);
bool compatible(Kind a, Kind b);
double scaleTo(Kind from, Kind to);
QString metricName(Kind kind);
QString sourceName(const Source &source);
QString addError(const Chart &chart, const Source &source); // empty if allowed
QColor nextColor(const Chart &chart);
QList<Source> catalog(const Snapshot &snapshot);
Source forProcess(const Device &device, const Process &process, Kind kind);
Plot plot(const Chart &chart, const Snapshot &snapshot);
Book defaults(const Snapshot &snapshot);
bool save(const QString &file, const Book &book, QString &error);
bool load(const QString &file, Book &book, QString &error);

// Assign or check a drop location without obscuring another chart.
inline bool fits(const Workspace &workspace, const QRect &area, int ignore = -1) {
    if (area.x() < 0 || area.y() < 0 || area.width() < minWidth || area.height() < minHeight ||
        area.right() >= columns || area.bottom() >= maxRows) return false;
    for (int i = 0; i < workspace.charts.size(); ++i)
        if (i != ignore && workspace.charts.at(i).rect.intersects(area)) return false;
    return true;
}
inline QRect placement(const Workspace &ws, QPoint at = {-1,-1}) {
    if (ws.charts.size() >= maxCharts) return {};
    const int width = ws.charts.isEmpty() ? columns : columns / 2;
    const int x = std::clamp(at.x(), 0, columns - width);
    const int y = std::clamp(at.y(), 0, maxRows - 5);
    if (at.x()>=0 && at.y()>=0 && !ws.charts.isEmpty()) {
        // A drop in a narrow gap should use that gap before looking farther
        // down the page. Align the right edge for drops near the last column.
        for (int h=5; h>=minHeight; --h) for (int w=width; w>=minWidth; --w) {
            QRect area(std::clamp(at.x(),0,columns-w),std::clamp(at.y(),0,maxRows-h),w,h);
            if (fits(ws,area)) return area;
        }
    }
    // Prefer the pointer position. Then search the same row before wrapping
    // to the next, allowing charts to be added below the current viewport.
    for (int i=0; i<=maxRows-5; ++i) {
        const int row = (y+i) % (maxRows-4);
        for (int dx=0; dx<=columns-width; ++dx) {
            for (int col : {x+dx,x-dx}) {
                const QRect area(col,row,width,5);
                if (fits(ws,area)) return area;
            }
        }
    }
    return {};
}
} // namespace monitor::dash
