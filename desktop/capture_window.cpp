#include "capture_window.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace monitor {

bool CaptureWindow::configure(const CaptureRule &rule) {
    if (!std::isfinite(rule.threshold) || rule.historyCapacity<1 ||
        rule.segmentCapacity<1) {
        lastError_=QStringLiteral("条件采集规则无效");
        return false;
    }
    if (rule.preWindowNs>std::numeric_limits<quint64>::max()-rule.postWindowNs) {
        lastError_=QStringLiteral("采集窗口溢出");
        return false;
    }
    rule_=rule;
    configured_=true;
    reset();
    return true;
}

bool CaptureWindow::arm() {
    if (!configured_) {
        lastError_=QStringLiteral("尚未配置条件采集规则");
        return false;
    }
    history_.clear();
    active_.clear();
    previousValue_=0;
    havePrevious_=false;
    triggerNs_=postDeadlineNs_=lastTriggerNs_=0;
    conflicts_=ignoredCooldown_=completed_=triggerCount_=missingConditions_=0;
    lastError_.clear();
    armed_=true;
    state_=rule_.preWindowNs ? CaptureState::Warming : CaptureState::Waiting;
    return true;
}

void CaptureWindow::disarm() {
    armed_=false;
    active_.clear();
    state_=CaptureState::Idle;
}

void CaptureWindow::reset() {
    armed_=false;
    history_.clear();
    active_.clear();
    previousValue_=0;
    havePrevious_=false;
    triggerNs_=postDeadlineNs_=lastTriggerNs_=0;
    conflicts_=ignoredCooldown_=completed_=triggerCount_=missingConditions_=0;
    lastError_.clear();
    state_=CaptureState::Idle;
}

bool CaptureWindow::condition(const CaptureSample &sample) const {
    if (!std::isfinite(sample.value)) return false;
    switch (rule_.comparator) {
    case CaptureComparator::Above: return sample.value>rule_.threshold;
    case CaptureComparator::Below: return sample.value<rule_.threshold;
    case CaptureComparator::Equal: return sample.value==rule_.threshold;
    case CaptureComparator::CrossAbove:
        return havePrevious_ && previousValue_<=rule_.threshold && sample.value>rule_.threshold;
    case CaptureComparator::CrossBelow:
        return havePrevious_ && previousValue_>=rule_.threshold && sample.value<rule_.threshold;
    }
    return false;
}

bool CaptureWindow::inCooldown(quint64 deviceNs) const {
    if (!lastTriggerNs_ || !rule_.cooldownNs) return false;
    if (deviceNs<lastTriggerNs_) return true;
    return deviceNs-lastTriggerNs_<rule_.cooldownNs;
}

void CaptureWindow::updateWarmState() {
    if (!armed_ || state_!=CaptureState::Warming || history_.empty()) return;
    const quint64 span=history_.back().deviceNs-history_.front().deviceNs;
    if (span>=rule_.preWindowNs) state_=CaptureState::Waiting;
}

void CaptureWindow::appendHistory(const CaptureSample &sample) {
    history_.push_back(sample);
    while (qsizetype(history_.size())>rule_.historyCapacity) history_.pop_front();
    updateWarmState();
}

std::optional<CaptureSegment> CaptureWindow::finish(bool postComplete,bool interrupted,
                                                    const QString &reason) {
    if (active_.isEmpty()) return std::nullopt;
    CaptureSegment segment;
    segment.samples=active_;
    segment.triggerNs=triggerNs_;
    segment.firstNs=segment.samples.first().deviceNs;
    segment.lastNs=segment.samples.last().deviceNs;
    segment.preRequestedNs=rule_.preWindowNs;
    segment.postRequestedNs=rule_.postWindowNs;
    segment.preWindowComplete=segment.firstNs<=
        (triggerNs_>=rule_.preWindowNs ? triggerNs_-rule_.preWindowNs : 0);
    segment.postWindowComplete=postComplete;
    segment.interrupted=interrupted;
    for (const auto &sample:segment.samples)
        if (!std::isfinite(sample.value)) ++segment.missingConditions;
    segment.reason=reason;
    active_.clear();
    ++completed_;
    if (interrupted) state_=CaptureState::Aborted;
    else if (rule_.repeat) {
        state_=history_.empty() ||
            history_.back().deviceNs-history_.front().deviceNs<rule_.preWindowNs
            ? CaptureState::Warming : CaptureState::Waiting;
    } else state_=CaptureState::Completed;
    return segment;
}

std::optional<CaptureSegment> CaptureWindow::push(const CaptureSample &sample) {
    if (!armed_ || !configured_ || !sample.deviceNs) {
        return std::nullopt;
    }
    if (!history_.empty() && sample.deviceNs<history_.back().deviceNs) {
        lastError_=QStringLiteral("设备时间戳倒退");
        return abort(lastError_);
    }
    const bool valid=std::isfinite(sample.value);
    const bool hit=valid && condition(sample);
    if (!valid) {
        ++missingConditions_;
        havePrevious_=false;
    } else {
        previousValue_=sample.value;
        havePrevious_=true;
    }
    appendHistory(sample);
    if (state_==CaptureState::PostTrigger) {
        if (active_.size()>=rule_.segmentCapacity) {
            lastError_=QStringLiteral("条件段样本超过上限");
            return abort(lastError_);
        }
        active_.append(sample);
        if (sample.deviceNs>=postDeadlineNs_)
            return finish(true,false,QStringLiteral("后窗完成"));
        if (hit) ++conflicts_;
        return std::nullopt;
    }
    if (state_!=CaptureState::Warming && state_!=CaptureState::Waiting) return std::nullopt;
    if (!hit) return std::nullopt;
    if (inCooldown(sample.deviceNs)) {
        ++ignoredCooldown_;
        return std::nullopt;
    }
    ++triggerCount_;
    lastTriggerNs_=sample.deviceNs;
    triggerNs_=sample.deviceNs;
    postDeadlineNs_=sample.deviceNs>std::numeric_limits<quint64>::max()-rule_.postWindowNs
        ? std::numeric_limits<quint64>::max() : sample.deviceNs+rule_.postWindowNs;
    active_.clear();
    const quint64 preStart=sample.deviceNs>=rule_.preWindowNs
        ? sample.deviceNs-rule_.preWindowNs : 0;
    for (const auto &entry:history_)
        if (entry.deviceNs>=preStart) active_.append(entry);
    if (active_.size()>rule_.segmentCapacity)
        active_.erase(active_.begin(),active_.begin()+
                      (active_.size()-rule_.segmentCapacity));
    if (!rule_.postWindowNs)
        return finish(true,false,QStringLiteral("后窗完成"));
    state_=CaptureState::PostTrigger;
    return std::nullopt;
}

std::optional<CaptureSegment> CaptureWindow::abort(const QString &reason) {
    if (state_!=CaptureState::PostTrigger || active_.isEmpty()) {
        lastError_=reason;
        if (armed_ && state_!=CaptureState::Completed) state_=CaptureState::Aborted;
        return std::nullopt;
    }
    lastError_=reason;
    return finish(false,true,reason);
}

std::optional<CaptureSegment> CaptureWindow::finish() {
    if (state_!=CaptureState::PostTrigger || active_.isEmpty()) {
        if (armed_ && state_!=CaptureState::Completed) state_=CaptureState::Completed;
        return std::nullopt;
    }
    return finish(false,false,QStringLiteral("用户停止"));
}

void CaptureWindow::cancel(const QString &reason) {
    lastError_=reason;
    active_.clear();
    armed_=false;
    state_=CaptureState::Aborted;
}

} // namespace monitor
