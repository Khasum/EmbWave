#pragma once

#include "widgets.h"
#include <algorithm>
#include <cmath>

namespace monitor {

// Keep both directions on the same decimal scale, including the hover values.
// The model always stores MB/s. A quiet SSH link often needs kB/s or B/s.
struct NetworkScale {
    double factor = 1;
    QString unit = "MB/s";

    explicit NetworkScale(double peak) {
        if (peak > 0 && peak < 0.001) {
            factor = 1e6;
            unit = "B/s";
        } else if (peak > 0 && peak < 1) {
            factor = 1e3;
            unit = "kB/s";
        }
    }

    QString rate(double value) const {
        if (!std::isfinite(value)) return "—";
        const double scaled = value * factor;
        const QString reading = scaled > 0 && scaled < 0.01
            ? QStringLiteral("<0.01") : QString::number(scaled, 'f', scaled < 10 ? 2 : 1);
        return reading + " " + unit;
    }
};

inline void drawLiveNetwork(Trend *chart, const QString &title, const Device *tx, const Device *rx,
                            bool showSources) {
    double peak = 0;
    const Device *sources[] = {tx, rx};
    for (int i = 0; i < 2; ++i) {
        const auto *d = sources[i];
        if (!d) continue;
        for (double v : i ? d->rxHistory : d->txHistory)
            if (std::isfinite(v)) peak = std::max(peak, v);
    }
    const NetworkScale scale(peak);
    QList<Series> lines;
    QStringList labels;
    for (int i = 0; i < 2; ++i) {
        const auto *d = sources[i];
        QString label = i ? "RX   " : "TX   ";
        QVector<double> values;
        if (!d) {
            label += "待匹配";
        } else {
            if (!d->online) label += "离线";
            else if (!d->interfaces.contains(d->interfaceName)) label += "接口不可用";
            else label += scale.rate(i ? d->rx : d->tx);
            if (showSources)
                label += "   ·   " + d->name + " / " + d->interfaceName;
            values = i ? d->rxHistory : d->txHistory;
            if (scale.factor != 1)
                for (auto &v : values) v *= scale.factor;
        }
        lines.append({label, i ? amber : teal, values});
        labels << label;
    }
    const double ceiling = std::max(1., peak * scale.factor * 1.05);
    const double step = std::pow(10., std::floor(std::log10(ceiling))) / 2;
    chart->setAccessibleName(title);
    chart->setAccessibleDescription(labels.join("   "));
    chart->setData(title, {}, lines, 0, std::ceil(ceiling / step) * step, scale.unit);
}

} // namespace monitor
