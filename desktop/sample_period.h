#pragma once

#include <QString>

namespace monitor {

// Keep profile validation, collector launch and snapshot validation in sync.
inline constexpr int samplePeriods[] = {500, 1000, 2000, 5000};

inline constexpr bool validInterval(int ms) {
    for (int period : samplePeriods)
        if (ms == period) return true;
    return false;
}

inline QString intervalText(int ms) {
    return ms < 1000 ? QString::number(ms) + " ms" : QString::number(ms / 1000) + " s";
}

} // namespace monitor
