#pragma once

#include "point_group.h"
#include <QByteArray>
#include <QWidget>
#include <functional>
#include <memory>

namespace monitor {

// Draft configuration is independent of the last acknowledged recording.
// The frame view refers to points by (capture, tag, ordinal), never by time.
class FramePanel final : public QWidget {
public:
    explicit FramePanel(const PointGroup &group);
    ~FramePanel() override;
    bool configure();
    bool configured() const;
    QByteArray configuration(const QString &build={}) const;
    QString resolve(QList<FrameLane> &lanes) const;
    QString description() const;
    void reset();
    void started();
    void refresh(bool force=false,bool changed=false);
    void revisit();
    bool locate(const QString &tag,quint64 ordinal);
    std::function<void(const QString &,quint64)> selected;
    std::function<void()> resumed;
private:
    struct Impl;
    std::unique_ptr<Impl> d;
};
} // namespace monitor
