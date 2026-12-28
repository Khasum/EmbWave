#pragma once

#include "source_transport.h"

#include <QList>
#include <QWidget>
#include <memory>
#include <optional>

namespace monitor {

// Only link-time locations leave this pane. Selecting a point never arms it.
struct SourcePoint {
    QString path;
    int line=0;
    quint64 pc=0, offset=0;
    QString instruction;
    bool verified=false;
    bool operator==(const SourcePoint&) const = default;
};

struct SourceMark {
    SourcePoint point;
    QString tag;
    bool active=false;
};

class SourceView final : public QWidget {
public:
    explicit SourceView(QWidget *parent = nullptr);
    ~SourceView() override;
    void setTarget(QString exe, QString debugFile, QString buildId, SourceFetch fetch,
                   QString deviceId = {});
    void clearTarget();
    std::function<void(const SourcePoint&)> pointRequested;
    void setPoint(std::optional<SourcePoint> point,bool armed);
    void setPoints(const QList<SourceMark> &marks,const QString &selected,bool busy);
    void revealPoint(const SourcePoint &point);
    bool canArm(const SourcePoint &point) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace monitor
