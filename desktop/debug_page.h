#pragma once
#include "session.h"
#include "conditional_point.h"
#include <QByteArray>
#include <QWidget>
#include <functional>
#include <memory>

namespace monitor {
class DebugPage final : public QWidget {
public:
    explicit DebugPage(QWidget *parent=nullptr);
    ~DebugPage() override;
    void refresh(Session *device);
    void open(Session *device,const Process &target);
    void closeSession();
    void emitRecordingConfig();
    void stopConditional(const QString &reason=QStringLiteral("录制停止"));
    void requestConditionSpoolDiscover();
    void requestConditionSpoolGetSession(const QString &sessionNonce,
                                         quint64 afterOrdinal=0,int limit=64,
                                         int maxBytes=256*1024);
    // Called on the GUI thread for each validated EWF1 batch after it is
    // ingested into FastHistory. Recording consumers should enqueue quickly.
    std::function<void(Session*,const QByteArray&,quint64)> rawFastBlock;
    // PointPanel uses the same recording owner as the Watch page.
    std::function<void(Session*,const QByteArray&,quint64)> rawPointEvent;
    std::function<bool(Session*,const ConditionalPointRule&,QString&)> conditionalStart;
    std::function<bool(Session*,const ConditionalPointRule&,QString&)> conditionalDeviceStart;
    std::function<bool(Session*,const ConditionalPointRule&,QString&)> conditionalDeviceArmed;
    std::function<bool(Session*,const QByteArray&,QString&)> conditionalIngest;
    std::function<bool(Session*,const QString&,QString&)> conditionalStop;
    std::function<bool(Session*,const QString&,QString&)> conditionalDeviceStop;
    std::function<bool(Session*,const QByteArray&,quint64,QString&)> conditionalSegment;
    std::function<bool(Session*,const QByteArray&,quint64,QString&)>
        conditionalRecoveredSegment;
    // Low-rate catalog, capability and FAST-plan records for replay setup.
    std::function<void(Session*,const QByteArray&)> rawConfig;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace monitor
