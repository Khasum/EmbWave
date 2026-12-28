#include "conditional_recorder.h"

namespace monitor {

bool ConditionalPointRecorder::start(RecordingController &sink,
                                     const ConditionalPointRule &rule,
                                     QString &error) {
    error.clear();
    if (active_) {
        error=QStringLiteral("条件录制已经启动");
        return false;
    }
    if (!sink.active()) {
        error=QStringLiteral("全量录制尚未启动");
        return false;
    }
    sink_=&sink;
    sinkError_.clear();
    if (!adapter_.configure(rule,[this](const CaptureSegment &segment) {
            if (!writeSegment(segment)) sinkError_=QStringLiteral("条件段写入失败");
        },&error)) {
        sink_=nullptr;
        return false;
    }
    if (!adapter_.arm()) {
        error=adapter_.lastError();
        sink_=nullptr;
        return false;
    }
    active_=true;
    return true;
}

bool ConditionalPointRecorder::writeSegment(const CaptureSegment &segment) {
    if (!sink_ || !sink_->active()) return false;
    return sink_->push(RecordingKind::ConditionJson,
                       encodeConditionalSegment(adapter_.rule(),segment),
                       segment.triggerNs);
}

bool ConditionalPointRecorder::ingest(const QByteArray &payload,QString &error) {
    error.clear();
    if (!active_) {
        error=QStringLiteral("条件录制尚未启动");
        return false;
    }
    sinkError_.clear();
    if (!adapter_.ingest(payload,&error)) return false;
    if (!sinkError_.isEmpty()) {
        error=sinkError_;
        return false;
    }
    return true;
}

bool ConditionalPointRecorder::stop(QString &error) {
    error.clear();
    if (!active_) return true;
    sinkError_.clear();
    adapter_.finish(QStringLiteral("用户停止"));
    active_=false;
    sink_=nullptr;
    if (!sinkError_.isEmpty()) {
        error=sinkError_;
        return false;
    }
    return true;
}

bool ConditionalPointRecorder::interrupt(const QString &reason,QString &error) {
    error.clear();
    if (!active_) return true;
    sinkError_.clear();
    adapter_.abort(reason);
    active_=false;
    sink_=nullptr;
    if (!sinkError_.isEmpty()) {
        error=sinkError_;
        return false;
    }
    return true;
}

} // namespace monitor
