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

QString nsText(quint64 value) {
    return QString::number(value);
}

bool readNs(const QJsonObject &object,const char *key,quint64 &value) {
    const auto text=object.value(key).toString();
    bool ok=false;
    value=text.toULongLong(&ok);
    return ok && !text.isEmpty() && QString::number(value)==text;
}

QJsonValue encodedValue(double value) {
    return std::isfinite(value)?QJsonValue(QString::number(value,'g',17)):QJsonValue();
}
}

QByteArray encodeConditionalSegment(const ConditionalPointRule &rule,
                                    const CaptureSegment &segment) {
    QJsonArray samples;
    for (const auto &sample:segment.samples) {
        QJsonObject row{{"ns",nsText(sample.deviceNs)},
                        {"value",encodedValue(sample.value)}};
        if (!sample.payload.isEmpty()) row.insert("payload",
            QString::fromLatin1(sample.payload.toBase64()));
        samples.append(row);
    }
    const auto &capture=rule.capture;
    const QJsonObject object{
        {"type","condition-segment"},{"version",1},{"tag",rule.tag},
        {"fieldIndex",rule.fieldIndex},{"comparator",int(capture.comparator)},
        {"threshold",QString::number(capture.threshold,'g',17)},
        {"preWindowNs",nsText(capture.preWindowNs)},
        {"postWindowNs",nsText(capture.postWindowNs)},
        {"repeat",capture.repeat},{"cooldownNs",nsText(capture.cooldownNs)},
        {"historyCapacity",int(capture.historyCapacity)},
        {"segmentCapacity",int(capture.segmentCapacity)},
        {"triggerNs",nsText(segment.triggerNs)},
        {"firstNs",nsText(segment.firstNs)},{"lastNs",nsText(segment.lastNs)},
        {"preWindowComplete",segment.preWindowComplete},
        {"postWindowComplete",segment.postWindowComplete},
        {"interrupted",segment.interrupted},
        {"missingConditions",nsText(segment.missingConditions)},
        {"reason",segment.reason},{"samples",samples}};
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

bool decodeConditionalSegment(const QByteArray &payload,
                              ConditionalPointRule &rule,
                              CaptureSegment &segment,
                              QString &error) {
    error.clear();
    const auto fail=[&](const QString &message) {error=message;return false;};
    QJsonParseError parseError;
    const auto document=QJsonDocument::fromJson(payload,&parseError);
    if (!document.isObject()) return fail("条件段 JSON 无效 · "+parseError.errorString());
    const auto object=document.object();
    if (object.value("type").toString()!="condition-segment" || object.value("version").toInt()!=1)
        return fail("条件段版本或类型无效");
    const auto tag=object.value("tag").toString();
    const int fieldIndex=object.value("fieldIndex").toInt(-1);
    const int comparator=object.value("comparator").toInt(0);
    bool thresholdOk=false;
    const double threshold=object.value("threshold").toString().toDouble(&thresholdOk);
    if (tag.isEmpty() || tag.size()>64 || fieldIndex<0 || fieldIndex>7 ||
        comparator<1 || comparator>5 || !thresholdOk || !std::isfinite(threshold))
        return fail("条件段规则无效");
    CaptureRule capture;
    capture.comparator=static_cast<CaptureComparator>(comparator);
    capture.threshold=threshold;
    if (!readNs(object,"preWindowNs",capture.preWindowNs) ||
        !readNs(object,"postWindowNs",capture.postWindowNs) ||
        !readNs(object,"cooldownNs",capture.cooldownNs) ||
        capture.preWindowNs>std::numeric_limits<quint64>::max()-capture.postWindowNs)
        return fail("条件段窗口无效");
    if (!object.value("repeat").isBool()) return fail("条件段重复标志无效");
    capture.repeat=object.value("repeat").toBool();
    if (object.contains("historyCapacity")) {
        const int capacity=object.value("historyCapacity").toInt(-1);
        if (capacity<=0 || capacity>65536) return fail("条件段缓存容量无效");
        capture.historyCapacity=capacity;
    }
    if (object.contains("segmentCapacity")) {
        const int capacity=object.value("segmentCapacity").toInt(-1);
        if (capacity<=0 || capacity>65536) return fail("条件段容量无效");
        capture.segmentCapacity=capacity;
    }
    if (!readNs(object,"triggerNs",segment.triggerNs) ||
        !readNs(object,"firstNs",segment.firstNs) ||
        !readNs(object,"lastNs",segment.lastNs))
        return fail("条件段时间无效");
    for (const auto key:{"preWindowComplete","postWindowComplete","interrupted"})
        if (!object.value(key).isBool()) return fail("条件段完整性标志无效");
    segment.preWindowComplete=object.value("preWindowComplete").toBool();
    segment.postWindowComplete=object.value("postWindowComplete").toBool();
    segment.interrupted=object.value("interrupted").toBool();
    if (!readNs(object,"missingConditions",segment.missingConditions) ||
        !object.value("reason").isString() || object.value("reason").toString().size()>2048)
        return fail("条件段诊断信息无效");
    const auto array=object.value("samples").toArray();
    if (!object.value("samples").isArray() || array.isEmpty() || array.size()>65536)
        return fail("条件段样本数量无效");
    QList<CaptureSample> samples;
    samples.reserve(array.size());
    for (const auto &value:array) {
        const auto row=value.toObject();
        quint64 ns;
        const auto encoded=row.value("value");
        if (row.isEmpty() || !readNs(row,"ns",ns) ||
            (!encoded.isString() && !encoded.isNull()))
            return fail("条件段样本无效");
        double numeric=std::numeric_limits<double>::quiet_NaN();
        if (encoded.isString()) {
            bool ok=false;
            numeric=encoded.toString().toDouble(&ok);
            if (!ok || !std::isfinite(numeric)) return fail("条件段数值无效");
        }
        QByteArray rowPayload;
        if (row.contains("payload")) {
            if (!row.value("payload").isString()) return fail("条件段载荷无效");
            rowPayload=QByteArray::fromBase64(row.value("payload").toString().toLatin1());
        }
        if (!samples.isEmpty() && ns<samples.back().deviceNs)
            return fail("条件段时间倒退");
        samples.append({ns,numeric,rowPayload});
    }
    if (!samples.isEmpty() && (samples.front().deviceNs!=segment.firstNs ||
        samples.back().deviceNs!=segment.lastNs)) return fail("条件段起止时间不匹配");
    rule={tag,fieldIndex,capture};
    segment.samples=std::move(samples);
    segment.preRequestedNs=capture.preWindowNs;
    segment.postRequestedNs=capture.postWindowNs;
    segment.reason=object.value("reason").toString();
    return true;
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
    quint64 priorNs=window_.lastDeviceNs();
    for (const auto &item:events) {
        const auto row=item.toArray();
        if (row.size()!=3) return fail(QStringLiteral("事件字段数量无效"));
        quint64 ns;
        if (!counter(row.at(0),ns) || !ns) return fail(QStringLiteral("事件时间无效"));
        if (priorNs && ns<priorNs) return fail(QStringLiteral("事件时间倒退"));
        priorNs=ns;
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
