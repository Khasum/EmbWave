#include "condition_capture.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>

namespace embwave::point {
namespace {
constexpr size_t sampleOverhead=sizeof(ConditionSample)+32;

std::string jsonString(const std::string &value) {
    std::string out="\"";
    for (const unsigned char c:value) {
        switch (c) {
        case '"': out+="\\\""; break;
        case '\\': out+="\\\\"; break;
        case '\b': out+="\\b"; break;
        case '\f': out+="\\f"; break;
        case '\n': out+="\\n"; break;
        case '\r': out+="\\r"; break;
        case '\t': out+="\\t"; break;
        default:
            if (c<0x20) {
                static constexpr char digits[]="0123456789abcdef";
                out+="\\u00";
                out+=digits[c>>4]; out+=digits[c&15];
            } else out+=char(c);
        }
    }
    return out+'"';
}

std::string base64(const std::string &value) {
    static constexpr char alphabet[]=
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((value.size()+2)/3*4);
    size_t i=0;
    while (i<value.size()) {
        const uint32_t a=static_cast<unsigned char>(value[i++]);
        const bool hasB=i<value.size();
        const uint32_t b=hasB?static_cast<unsigned char>(value[i++]):0;
        const bool hasC=i<value.size();
        const uint32_t c=hasC?static_cast<unsigned char>(value[i++]):0;
        out+=alphabet[(a>>2)&63];
        out+=alphabet[((a&3)<<4)|(b>>4)];
        out+=hasB?alphabet[((b&15)<<2)|(c>>6)]:'=';
        out+=hasC?alphabet[c&63]:'=';
    }
    return out;
}

std::string ns(uint64_t value) { return std::to_string(value); }

std::string realText(double value) {
    char text[64];
    std::snprintf(text,sizeof(text),"%.17g",value);
    return text;
}
}

bool ConditionCapture::validComparator(ConditionComparator comparator) {
    const auto value=static_cast<unsigned>(comparator);
    return value>=static_cast<unsigned>(ConditionComparator::Above) &&
           value<=static_cast<unsigned>(ConditionComparator::Equal);
}

bool ConditionCapture::configure(const ConditionRule &rule,SegmentCallback callback,
                                 std::string *error) {
    const auto fail=[&](const char *message) {
        lastError_=message;
        if (error) *error=lastError_;
        return false;
    };
    if (rule.tag.empty() || rule.tag.size()>64) return fail("条件采集点名称无效");
    if (rule.fieldIndex>=8) return fail("条件变量索引无效");
    if (!validComparator(rule.comparator) || !std::isfinite(rule.threshold))
        return fail("条件比较规则无效");
    if (!rule.historyCapacity || !rule.historyBytes || !rule.segmentCapacity)
        return fail("条件缓存容量无效");
    if (rule.preWindowNs>std::numeric_limits<uint64_t>::max()-rule.postWindowNs)
        return fail("条件窗口溢出");
    rule_=rule;
    callback_=std::move(callback);
    configured_=true;
    reset();
    lastError_.clear();
    return true;
}

bool ConditionCapture::arm(std::string *error) {
    if (!configured_) {
        lastError_="尚未配置条件采集规则";
        if (error) *error=lastError_;
        return false;
    }
    history_.clear();
    active_.clear();
    previous_.reset();
    triggerNs_=postDeadlineNs_=lastTriggerNs_=0;
    historyBytes_=0;
    conflicts_=segmentConflicts_=ignoredCooldown_=completed_=triggerCount_=missingConditions_=0;
    lastError_.clear();
    armed_=true;
    state_=rule_.preWindowNs ? ConditionState::Warming : ConditionState::Waiting;
    return true;
}

void ConditionCapture::reset() {
    armed_=false;
    history_.clear();
    active_.clear();
    previous_.reset();
    triggerNs_=postDeadlineNs_=lastTriggerNs_=0;
    historyBytes_=0;
    conflicts_=segmentConflicts_=ignoredCooldown_=completed_=triggerCount_=missingConditions_=0;
    lastError_.clear();
    state_=ConditionState::Idle;
}

bool ConditionCapture::condition(const ConditionSample &sample) const {
    if (!sample.value || !std::isfinite(*sample.value)) return false;
    const auto value=*sample.value;
    switch (rule_.comparator) {
    case ConditionComparator::Above: return value>rule_.threshold;
    case ConditionComparator::Below: return value<rule_.threshold;
    case ConditionComparator::Equal: return value==rule_.threshold;
    case ConditionComparator::CrossAbove:
        return previous_ && *previous_<=rule_.threshold && value>rule_.threshold;
    case ConditionComparator::CrossBelow:
        return previous_ && *previous_>=rule_.threshold && value<rule_.threshold;
    }
    return false;
}

bool ConditionCapture::inCooldown(uint64_t deviceNs) const {
    if (!lastTriggerNs_ || !rule_.cooldownNs) return false;
    if (deviceNs<lastTriggerNs_) return true;
    return deviceNs-lastTriggerNs_<rule_.cooldownNs;
}

void ConditionCapture::updateWarmState() {
    if (state_!=ConditionState::Warming || history_.empty()) return;
    if (history_.back().deviceNs-history_.front().deviceNs>=rule_.preWindowNs)
        state_=ConditionState::Waiting;
}

void ConditionCapture::appendHistory(const ConditionSample &sample) {
    history_.push_back(sample);
    historyBytes_+=sampleOverhead+sample.payload.size();
    while (history_.size()>rule_.historyCapacity || historyBytes_>rule_.historyBytes) {
        if (history_.empty()) break;
        historyBytes_-=sampleOverhead+history_.front().payload.size();
        history_.pop_front();
    }
    updateWarmState();
}

void ConditionCapture::report(const std::optional<ConditionSegment> &segment) const {
    if (segment && callback_) callback_(*segment);
}

std::optional<ConditionSegment> ConditionCapture::complete(bool postComplete,
                                                            bool interrupted,
                                                            const std::string &reason) {
    if (active_.empty()) return std::nullopt;
    ConditionSegment segment;
    segment.rule=rule_;
    segment.samples=active_;
    segment.triggerNs=triggerNs_;
    segment.firstNs=segment.samples.front().deviceNs;
    segment.lastNs=segment.samples.back().deviceNs;
    segment.preWindowComplete=segment.firstNs<=
        (triggerNs_>=rule_.preWindowNs?triggerNs_-rule_.preWindowNs:0);
    segment.postWindowComplete=postComplete;
    segment.interrupted=interrupted;
    segment.conflicts=segmentConflicts_;
    for (const auto &sample:segment.samples)
        if (!sample.value || !std::isfinite(*sample.value)) ++segment.missingConditions;
    segment.reason=reason;
    active_.clear();
    ++completed_;
    if (interrupted) state_=ConditionState::Aborted;
    else if (rule_.repeat) {
        state_=history_.empty() ||
            history_.back().deviceNs-history_.front().deviceNs<rule_.preWindowNs
            ?ConditionState::Warming:ConditionState::Waiting;
    } else state_=ConditionState::Completed;
    report(segment);
    return segment;
}

std::optional<ConditionSegment> ConditionCapture::push(const ConditionSample &sample,
                                                        std::string *error) {
    if (!armed_ || !configured_) return std::nullopt;
    if (!sample.deviceNs) {
        lastError_="条件样本时间无效";
        if (error) *error=lastError_;
        return abort(lastError_);
    }
    if (sample.payload.size()+sampleOverhead>rule_.historyBytes) {
        lastError_="条件样本超过缓存上限";
        if (error) *error=lastError_;
        return abort(lastError_);
    }
    if (!history_.empty() && sample.deviceNs<history_.back().deviceNs) {
        lastError_="设备时间戳倒退";
        if (error) *error=lastError_;
        return abort(lastError_);
    }
    const bool valid=sample.value && std::isfinite(*sample.value);
    const bool hit=valid && condition(sample);
    if (!valid) {
        ++missingConditions_;
        previous_.reset();
    } else previous_=sample.value;
    appendHistory(sample);
    if (state_==ConditionState::PostTrigger) {
        if (active_.size()>=rule_.segmentCapacity) {
            lastError_="条件段样本超过上限";
            if (error) *error=lastError_;
            return abort(lastError_);
        }
        active_.push_back(sample);
        if (sample.deviceNs>=postDeadlineNs_)
            return complete(true,false,"后窗完成");
        if (hit) {
            ++conflicts_;
            ++segmentConflicts_;
        }
        return std::nullopt;
    }
    if (state_!=ConditionState::Warming && state_!=ConditionState::Waiting)
        return std::nullopt;
    if (!hit) return std::nullopt;
    if (inCooldown(sample.deviceNs)) {
        ++ignoredCooldown_;
        return std::nullopt;
    }
    ++triggerCount_;
    lastTriggerNs_=triggerNs_=sample.deviceNs;
    segmentConflicts_=0;
    postDeadlineNs_=sample.deviceNs>std::numeric_limits<uint64_t>::max()-rule_.postWindowNs
        ?std::numeric_limits<uint64_t>::max():sample.deviceNs+rule_.postWindowNs;
    active_.clear();
    const auto preStart=sample.deviceNs>=rule_.preWindowNs?
        sample.deviceNs-rule_.preWindowNs:0;
    for (const auto &entry:history_)
        if (entry.deviceNs>=preStart) active_.push_back(entry);
    if (active_.size()>rule_.segmentCapacity) {
        const auto erase=active_.size()-rule_.segmentCapacity;
        active_.erase(active_.begin(),active_.begin()+static_cast<std::ptrdiff_t>(erase));
    }
    if (!rule_.postWindowNs) return complete(true,false,"后窗完成");
    state_=ConditionState::PostTrigger;
    return std::nullopt;
}

std::optional<ConditionSegment> ConditionCapture::finish(const std::string &reason) {
    if (state_!=ConditionState::PostTrigger || active_.empty()) {
        if (armed_ && state_!=ConditionState::Completed) state_=ConditionState::Completed;
        return std::nullopt;
    }
    return complete(false,false,reason);
}

std::optional<ConditionSegment> ConditionCapture::abort(const std::string &reason) {
    if (state_!=ConditionState::PostTrigger || active_.empty()) {
        lastError_=reason;
        if (armed_ && state_!=ConditionState::Completed) state_=ConditionState::Aborted;
        return std::nullopt;
    }
    lastError_=reason;
    return complete(false,true,reason);
}

std::string encodeConditionSegment(const ConditionSegment &segment) {
    const auto &rule=segment.rule;
    std::string out="{\"type\":\"condition-segment\",\"version\":1,\"tag\":"+
        jsonString(rule.tag)+",\"fieldIndex\":"+std::to_string(rule.fieldIndex)+
        ",\"comparator\":"+std::to_string(static_cast<unsigned>(rule.comparator))+
        ",\"threshold\":"+jsonString(realText(rule.threshold))+
        ",\"preWindowNs\":"+jsonString(ns(rule.preWindowNs))+
        ",\"postWindowNs\":"+jsonString(ns(rule.postWindowNs))+
        ",\"repeat\":"+(rule.repeat?"true":"false")+
        ",\"cooldownNs\":"+jsonString(ns(rule.cooldownNs))+
        ",\"historyCapacity\":"+std::to_string(rule.historyCapacity)+
        ",\"segmentCapacity\":"+std::to_string(rule.segmentCapacity)+
        ",\"triggerNs\":"+jsonString(ns(segment.triggerNs))+
        ",\"firstNs\":"+jsonString(ns(segment.firstNs))+
        ",\"lastNs\":"+jsonString(ns(segment.lastNs))+
        ",\"preWindowComplete\":"+(segment.preWindowComplete?"true":"false")+
        ",\"postWindowComplete\":"+(segment.postWindowComplete?"true":"false")+
        ",\"interrupted\":"+(segment.interrupted?"true":"false")+
        ",\"missingConditions\":"+jsonString(ns(segment.missingConditions))+
        ",\"conflicts\":"+jsonString(ns(segment.conflicts))+
        ",\"reason\":"+jsonString(segment.reason)+",\"samples\":[";
    for (size_t i=0;i<segment.samples.size();++i) {
        if (i) out+=',';
        const auto &sample=segment.samples[i];
        out+="{\"ns\":"+jsonString(ns(sample.deviceNs))+",\"value\":";
        if (sample.value && std::isfinite(*sample.value))
            out+=jsonString(realText(*sample.value));
        else out+="null";
        if (!sample.payload.empty())
            out+=",\"payload\":"+jsonString(base64(sample.payload));
        out+='}';
    }
    return out+"]}";
}

} // namespace embwave::point
