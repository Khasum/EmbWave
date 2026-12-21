#pragma once

#include "widgets.h"
#include <algorithm>
#include <cmath>
#include <utility>

namespace monitor {

// Keep the period implicit in the vector length. Retired points outside the
// shared minute must not set the chart range or unit for another live source.
inline QVector<double> visibleHistory(QVector<double> values, double ageSeconds) {
    if (ageSeconds<=0 || values.isEmpty()) return values;
    const auto count = std::min(values.size(), qsizetype(std::ceil(ageSeconds*(values.size()-1)/60.)));
    std::fill_n(values.begin(),count,missingReading);
    return values;
}

// Keep both directions on the same decimal scale, including the hover values.
// The model always stores MB/s. A quiet SSH link often needs kB/s or B/s.
struct NetworkScale {
    double factor = 1;
    QString unit = "MB/s";

    explicit NetworkScale(double peak, const QString &requestedUnit = {}) {
        if (requestedUnit == "Mbit/s") {
            factor = 8;
            unit = requestedUnit;
        } else if (requestedUnit == "MB/s") {
            return;
        } else if (peak > 0 && peak < 0.001) {
            factor = 1e6;
            unit = "B/s";
        } else if (peak > 0 && peak < 1) {
            factor = 1e3;
            unit = "kB/s";
        }
    }

    QString number(double value) const {
        if (!std::isfinite(value)) return "—";
        const double scaled = value * factor;
        return scaled > 0 && scaled < 1 ? QString::number(scaled, 'g', 3)
                                        : QString::number(scaled, 'f', scaled < 10 ? 2 : 1);
    }

    QString rate(double value) const {
        return std::isfinite(value) ? number(value) + " " + unit : QStringLiteral("—");
    }
};

inline void drawLiveNetwork(Trend *chart, const QString &title, const Device *tx, const Device *rx,
                            bool showSources, const QString &requestedUnit = {}) {
    double peak = 0;
    const Device *sources[] = {tx, rx};
    QVector<double> history[2];
    for (int i = 0; i < 2; ++i) {
        const auto *d = sources[i];
        if (!d) continue;
        history[i] = visibleHistory(i ? d->rxHistory : d->txHistory, showSources ? d->displayAge : 0.);
        for (double v : std::as_const(history[i]))
            if (std::isfinite(v)) peak = std::max(peak, v);
    }
    const NetworkScale scale(peak, requestedUnit);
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
            values = std::move(history[i]);
            if (scale.factor != 1)
                for (auto &v : values) v *= scale.factor;
        }
        lines.append({label, i ? amber : teal, values, showSources && d ? d->displayAge : 0.});
        labels << label;
    }
    const double ceiling = peak > 0 ? peak * scale.factor * 1.05 : 1.;
    const double step = std::pow(10., std::floor(std::log10(ceiling))) / 2;
    chart->setAccessibleName(title);
    chart->setAccessibleDescription(labels.join("   "));
    chart->setData(title, {}, lines, 0, std::ceil(ceiling / step) * step, scale.unit);
}

} // namespace monitor
