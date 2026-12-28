#pragma once

#include "capture_window.h"

#include <QByteArray>
#include <QString>
#include <functional>
#include <optional>

namespace monitor {

// Adapts already decoded PointJson event batches to the transport-neutral
// CaptureWindow state machine. It is deliberately separate from RecordingController
// so callers can choose whether completed segments are written, displayed, or
// forwarded to another bounded sink.
struct ConditionalPointRule {
    QString tag;
    int fieldIndex=-1;
    CaptureRule capture;
};

// EWREC keeps a completed conditional segment as a self-describing JSON
// block. Integer timestamps are encoded as decimal strings so replay never
// loses nanosecond precision in a JSON number.
QByteArray encodeConditionalSegment(const ConditionalPointRule &rule,
                                    const CaptureSegment &segment);
bool decodeConditionalSegment(const QByteArray &payload,
                              ConditionalPointRule &rule,
                              CaptureSegment &segment,
                              QString &error);

class ConditionalPointAdapter final {
public:
    using SegmentCallback=std::function<void(const CaptureSegment &)>;

    ConditionalPointAdapter() = default;
    explicit ConditionalPointAdapter(const ConditionalPointRule &rule,
                                     SegmentCallback callback={}) {
        configure(rule,std::move(callback));
    }

    bool configure(const ConditionalPointRule &rule,SegmentCallback callback={},
                   QString *error=nullptr);
    bool arm();
    // A non-matching tag is ignored and returns true. A malformed matching
    // frame returns false and leaves the prior valid state intact.
    bool ingest(const QByteArray &payload,QString *error=nullptr);
    std::optional<CaptureSegment> finish(const QString &reason=QStringLiteral("用户停止"));
    std::optional<CaptureSegment> abort(const QString &reason=QStringLiteral("设备退出"));
    void reset();

    const ConditionalPointRule &rule() const { return rule_; }
    const CaptureWindow &window() const { return window_; }
    quint64 acceptedEvents() const { return acceptedEvents_; }
    quint64 ignoredFrames() const { return ignoredFrames_; }
    quint64 invalidFrames() const { return invalidFrames_; }
    const QString &lastError() const { return lastError_; }

private:
    bool emitSegment(const std::optional<CaptureSegment> &segment);
    ConditionalPointRule rule_{};
    CaptureWindow window_;
    SegmentCallback callback_;
    bool configured_=false;
    bool armed_=false;
    quint64 acceptedEvents_=0,ignoredFrames_=0,invalidFrames_=0;
    QString lastError_;
};

} // namespace monitor
