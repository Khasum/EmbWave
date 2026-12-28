#pragma once

#include "conditional_point.h"
#include "recording.h"

namespace monitor {

// Explicit opt-in bridge from a conditional PointJson adapter to EWREC. It
// never changes the existing full-recording path and never blocks the target
// thread. A failed bounded queue push is surfaced to the caller as an error.
class ConditionalPointRecorder final {
public:
    ConditionalPointRecorder() = default;
    ~ConditionalPointRecorder() = default;
    ConditionalPointRecorder(const ConditionalPointRecorder &) = delete;
    ConditionalPointRecorder &operator=(const ConditionalPointRecorder &) = delete;

    bool start(RecordingController &sink,const ConditionalPointRule &rule,
               QString &error);
    bool ingest(const QByteArray &payload,QString &error);
    bool stop(QString &error);
    bool interrupt(const QString &reason,QString &error);
    bool active() const { return active_; }
    const ConditionalPointAdapter &adapter() const { return adapter_; }

private:
    bool writeSegment(const CaptureSegment &segment);
    RecordingController *sink_=nullptr;
    ConditionalPointAdapter adapter_;
    bool active_=false;
    QString sinkError_;
};

} // namespace monitor
