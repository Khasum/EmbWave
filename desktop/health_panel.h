#pragma once

#include <QWidget>
#include <array>

class QLabel;

namespace monitor {
struct Device;

// Receives the current Session snapshot, even when the main view is frozen.
class HealthPanel final : public QWidget {
public:
    explicit HealthPanel(QWidget *parent = nullptr);
    void refresh(const Device &d);

private:
    QLabel *collector_, *cadence_, *clock_, *reference_, *process_, *reasons_, *metadata_;
    std::array<std::array<QLabel*, 4>, 2> values_{};
};
} // namespace monitor
