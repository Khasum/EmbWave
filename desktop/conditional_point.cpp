#include "conditional_point.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <cmath>
#include <limits>

namespace monitor {
namespace {
bool counter(QJsonValue value,quint64 &out) {
    if (!value.isString()) return false;
    bool ok=false;
    const auto text=value.toString();
    out=text.toULongLong(&ok);
    return ok && !text.isEmpty() && QString::number(out)==text;
}
}

bool ConditionalPointAdapter::configure(const ConditionalPointRule &rule,
                                        SegmentCallback callback,QString *error) {
    const auto fail=[&](const QString &message) {
        lastError_=message;
        if (error) *error=message;
        return false;
    };
    if (rule.tag.isEmpty() || rule.tag.size()>64)
        return fail(QStringLiteral("条件采集点名称无效"));
    if (rule.fieldIndex<0 || rule.fieldIndex>7)
        return fail(QStringLiteral("条件变量索引无效"));
    if (!window_.configure(rule.capture))
        return fail(window_.lastError());
    rule_=rule;
    callback_=std::move(callback);
    configured_=true;
    armed_=false;
    acceptedEvents_=ignoredFrames_=invalidFrames_=0;
    lastError_.clear();
    return true;
}

bool ConditionalPointAdapter::arm() {
    if (!configured_) {
        lastError_=QStringLiteral("尚未配置条件采集点");
        return false;
    }
    if (!window_.arm()) {
        lastError_=window_.lastError();
        return false;
    }
    armed_=true;
    lastError_.clear();
    return true;
}

bool ConditionalPointAdapter::emitSegment(const std::optional<CaptureSegment> &segment) {
    if (!segment) return true;
    if (callback_) callback_(*segment);
    return true;
}

bool ConditionalPointAdapter::ingest(const QByteArray &payload,QString *error) {
    const auto fail=[&](const QString &message) {
        ++invalidFrames_;
        lastError_=message;
        if (error) *error=message;
        return false;
    };
    if (!armed_) return fail(QStringLiteral("条件采集点尚未布防"));
    QJsonParseError parseError;
    const auto document=QJsonDocument::fromJson(payload,&parseError);
    if (!document.isObject())
        return fail(QStringLiteral("PointJson 不是对象 · ")+parseError.errorString());
    const auto object=document.object();
    if (object.value("type").toString()!="events")
        return fail(QStringLiteral("PointJson 类型不是 events"));
    if (object.value("tag").toString()!=rule_.tag) {
        ++ignoredFrames_;
        return true;
    }
    if (!object.value("events").isArray() || object.value("events").toArray().size()>256)
        return fail(QStringLiteral("事件批次无效"));
    const auto events=object.value("events").toArray();
    QList<CaptureSample> batch;
    batch.reserve(events.size());
    for (const auto &item:events) {
        const auto row=item.toArray();
        if (row.size()!=3) return fail(QStringLiteral("事件字段数量无效"));
        quint64 ns;
        if (!counter(row.at(0),ns) || !ns) return fail(QStringLiteral("事件时间无效"));
        const auto values=row.at(2).toArray();
        if (!row.at(2).isArray() || rule_.fieldIndex>=values.size())
            return fail(QStringLiteral("条件变量缺少值"));
        double numeric=std::numeric_limits<double>::quiet_NaN();
        const auto field=values.at(rule_.fieldIndex);
        if (!field.isNull()) {
            if (!field.isString()) return fail(QStringLiteral("条件变量格式无效"));
            const auto text=field.toString();
            if (text.isEmpty() || text.size()>48 || text.trimmed()!=text)
                return fail(QStringLiteral("条件变量格式无效"));
            bool ok=false;
            numeric=text.toDouble(&ok);
            if (!ok || !std::isfinite(numeric))
                return fail(QStringLiteral("条件变量数值无效"));
        }
        const auto samplePayload=QJsonDocument(row).toJson(QJsonDocument::Compact);
        batch.append({ns,numeric,samplePayload});
    }
    for (const auto &sample:batch) {
        const auto segment=window_.push(sample);
        if (!window_.lastError().isEmpty()) {
            lastError_=window_.lastError();
            if (error) *error=lastError_;
            return false;
        }
        ++acceptedEvents_;
        if (!emitSegment(segment)) return fail(QStringLiteral("条件段回调失败"));
    }
    lastError_.clear();
    return true;
}

std::optional<CaptureSegment> ConditionalPointAdapter::finish(const QString &reason) {
    const auto result=window_.finish();
    armed_=false;
    if (result) {
        auto segment=*result;
        segment.reason=reason;
        if (callback_) callback_(segment);
        return segment;
    }
    return std::nullopt;
}

std::optional<CaptureSegment> ConditionalPointAdapter::abort(const QString &reason) {
    const auto result=window_.abort(reason);
    armed_=false;
    if (result && callback_) callback_(*result);
    return result;
}

void ConditionalPointAdapter::reset() {
    window_.reset();
    armed_=false;
    acceptedEvents_=ignoredFrames_=invalidFrames_=0;
    lastError_.clear();
}

} // namespace monitor
