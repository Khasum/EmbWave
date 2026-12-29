#include "frame_compare.h"

#include <QHash>
#include <QSet>
#include <QtGlobal>
#include <cmath>
#include <limits>

namespace monitor {
namespace {

std::optional<qint64> signedDifference(quint64 value,quint64 zero) {
    if (value>=zero) {
        const quint64 d=value-zero;
        if (d>quint64(std::numeric_limits<qint64>::max())) return {};
        return qint64(d);
    }
    const quint64 d=zero-value;
    // qint64's minimum value cannot be represented as a positive qint64.
    if (d>quint64(std::numeric_limits<qint64>::max())) return {};
    return -qint64(d);
}

std::optional<qint64> signedDuration(const std::optional<quint64> &duration) {
    if (!duration || *duration>quint64(std::numeric_limits<qint64>::max())) return {};
    return qint64(*duration);
}

struct HitState {
    enum class Kind {Missing,Ambiguous,Unique};
    Kind kind=Kind::Missing;
    quint64 ns=0;
};

HitState hitState(const FrameRow &row,int lane) {
    if (lane<0 || lane>=row.hits.size() || row.hits.at(lane).isEmpty())
        return {};
    const auto &hits=row.hits.at(lane);
    if (hits.size()!=1) return {HitState::Kind::Ambiguous,0};
    if (!hits.front().ns) return {};
    return {HitState::Kind::Unique,hits.front().ns};
}

std::optional<qint64> delta(const std::optional<qint64> &other,
                            const std::optional<qint64> &base) {
    if (!other || !base) return {};
    if ((*other>0 && *base<std::numeric_limits<qint64>::min()+*other) ||
        (*other<0 && *base>std::numeric_limits<qint64>::max()+*other)) return {};
    return *other-*base;
}

std::optional<double> number(const QString &value) {
    bool ok=false;
    const double parsed=value.toDouble(&ok);
    if (!ok || !std::isfinite(parsed)) return {};
    return parsed;
}

QString numberText(double value) {
    if (!std::isfinite(value)) return {};
    return QString::number(value,'g',17);
}

struct Decimal {
    bool negative=false;
    QString digits;
};

QString normalizeDigits(QString digits) {
    int first=0;
    while (first+1<digits.size() && digits.at(first)=='0') ++first;
    return digits.mid(first);
}

std::optional<Decimal> decimal(const QString &value,bool unsignedOnly) {
    if (value.isEmpty()) return {};
    int at=0;
    bool negative=false;
    if (value.at(0)=='-' || value.at(0)=='+') {
        negative=value.at(0)=='-';
        at=1;
    }
    if (negative && unsignedOnly) return {};
    if (at==value.size()) return {};
    for (int i=at;i<value.size();++i)
        if (!value.at(i).isDigit() || value.at(i)<'0' || value.at(i)>'9') return {};
    Decimal result{negative,normalizeDigits(value.mid(at))};
    if (result.digits=="0") result.negative=false;
    return result;
}

int compareDigits(const QString &a,const QString &b) {
    if (a.size()!=b.size()) return a.size()<b.size()?-1:1;
    return a==b?0:(a<b?-1:1);
}

QString addDigits(const QString &a,const QString &b) {
    QString result;
    int i=a.size()-1,j=b.size()-1,carry=0;
    while (i>=0 || j>=0 || carry) {
        const int sum=(i>=0?a.at(i).unicode()-'0':0)+
            (j>=0?b.at(j).unicode()-'0':0)+carry;
        result.prepend(QChar('0'+sum%10));
        carry=sum/10;--i;--j;
    }
    return normalizeDigits(result);
}

QString subtractDigits(QString a,QString b) {
    // Caller guarantees a >= b >= 0.
    QString result;
    int i=a.size()-1,j=b.size()-1,borrow=0;
    while (i>=0) {
        int value=a.at(i).unicode()-'0'-borrow-(j>=0?b.at(j).unicode()-'0':0);
        if (value<0) {value+=10;borrow=1;} else borrow=0;
        result.prepend(QChar('0'+value));
        --i;--j;
    }
    return normalizeDigits(result);
}

QString signedDecimalText(const Decimal &value) {
    return value.negative && value.digits!="0"?"-"+value.digits:value.digits;
}

std::optional<QString> integerDifference(const QString &a,const QString &b,bool unsignedOnly) {
    const auto left=decimal(a,unsignedOnly),right=decimal(b,unsignedOnly);
    if (!left || !right) return {};
    Decimal result;
    if (left->negative==right->negative) {
        const int order=compareDigits(left->digits,right->digits);
        if (order==0) return QStringLiteral("0");
        if (order>0) {
            result.negative=left->negative;
            result.digits=subtractDigits(left->digits,right->digits);
        } else {
            result.negative=!left->negative;
            result.digits=subtractDigits(right->digits,left->digits);
        }
    } else {
        result.negative=left->negative;
        result.digits=addDigits(left->digits,right->digits);
    }
    return signedDecimalText(result);
}

bool integerType(const QString &type) {
    const auto lower=type.toLower();
    if (lower.contains("float") || lower.contains("double")) return false;
    return lower.contains("int") || lower.contains("long") || lower.contains("short") ||
        lower.contains("char") || lower.contains("size_t");
}

bool unsignedType(const QString &type) {
    const auto lower=type.toLower();
    return lower.contains("unsigned") || lower.startsWith('u') || lower.contains("size_t");
}

} // namespace

bool FrameComparison::valid() const {
    if (issue!=FrameCompareIssue::None || stages.isEmpty()) return false;
    for (const auto &stage:stages)
        if (stage.issue!=StageCompareIssue::None || !stage.baseOffsetNs ||
            !stage.otherOffsetNs || (stage.tag.isEmpty())) return false;
    return true;
}

FrameComparison compareFrames(const QStringList &tags,
                              const FrameRow &base,
                              const FrameRow &other,
                              int zeroLane) {
    FrameComparison result;
    result.baseId=base.id;
    result.otherId=other.id;
    result.zeroLane=zeroLane;
    if (tags.isEmpty() || base.hits.isEmpty() || other.hits.isEmpty()) {
        result.issue=FrameCompareIssue::EmptyFrame;
        return result;
    }
    if (tags.size()!=base.hits.size() || tags.size()!=other.hits.size()) {
        result.issue=FrameCompareIssue::ShapeMismatch;
        return result;
    }
    if (zeroLane<0 || zeroLane>=tags.size()) {
        result.issue=FrameCompareIssue::ZeroMissing;
    }
    const auto baseZero=hitState(base,zeroLane);
    const auto otherZero=hitState(other,zeroLane);
    if (result.issue==FrameCompareIssue::None &&
        (baseZero.kind==HitState::Kind::Ambiguous || otherZero.kind==HitState::Kind::Ambiguous)) {
        result.issue=FrameCompareIssue::ZeroAmbiguous;
    } else if (result.issue==FrameCompareIssue::None &&
               (baseZero.kind!=HitState::Kind::Unique || otherZero.kind!=HitState::Kind::Unique)) {
        result.issue=FrameCompareIssue::ZeroMissing;
    }

    result.stages.reserve(tags.size());
    for (int i=0;i<tags.size();++i) {
        FrameStageComparison stage;
        stage.tag=tags.at(i);
        const auto a=hitState(base,i),b=hitState(other,i);
        if (a.kind==HitState::Kind::Missing) stage.issue=StageCompareIssue::MissingBase;
        else if (a.kind==HitState::Kind::Ambiguous) stage.issue=StageCompareIssue::AmbiguousBase;
        else if (b.kind==HitState::Kind::Missing) stage.issue=StageCompareIssue::MissingOther;
        else if (b.kind==HitState::Kind::Ambiguous) stage.issue=StageCompareIssue::AmbiguousOther;
        if (a.kind==HitState::Kind::Unique && baseZero.kind==HitState::Kind::Unique) {
            stage.baseOffsetNs=signedDifference(a.ns,baseZero.ns);
            if (!stage.baseOffsetNs && stage.issue==StageCompareIssue::None)
                stage.issue=StageCompareIssue::TimestampOverflow;
        }
        if (b.kind==HitState::Kind::Unique && otherZero.kind==HitState::Kind::Unique) {
            stage.otherOffsetNs=signedDifference(b.ns,otherZero.ns);
            if (!stage.otherOffsetNs && stage.issue==StageCompareIssue::None)
                stage.issue=StageCompareIssue::TimestampOverflow;
        }
        stage.offsetDeltaNs=delta(stage.otherOffsetNs,stage.baseOffsetNs);
        if (i>0) {
            stage.baseDurationNs=signedDuration(base.duration(i-1,i));
            stage.otherDurationNs=signedDuration(other.duration(i-1,i));
            stage.durationDeltaNs=delta(stage.otherDurationNs,stage.baseDurationNs);
        }
        // Keep the measured offsets while explicitly flagging a row whose
        // stage ordering is invalid.  The UI can still inspect partial data.
        if (stage.issue==StageCompareIssue::None && base.reversed())
            stage.issue=StageCompareIssue::ReversedBase;
        if (stage.issue==StageCompareIssue::None && other.reversed())
            stage.issue=StageCompareIssue::ReversedOther;
        result.stages.append(stage);
    }
    return result;
}

QString frameCompareIssueText(FrameCompareIssue issue) {
    switch (issue) {
    case FrameCompareIssue::None: return {};
    case FrameCompareIssue::EmptyFrame: return QStringLiteral("帧没有可比较的阶段");
    case FrameCompareIssue::ShapeMismatch: return QStringLiteral("两个帧的采集点布局不兼容");
    case FrameCompareIssue::ZeroMissing: return QStringLiteral("共同零点缺测");
    case FrameCompareIssue::ZeroAmbiguous: return QStringLiteral("共同零点有多个候选命中");
    case FrameCompareIssue::TimestampOverflow: return QStringLiteral("时间差超出有符号范围");
    }
    return QStringLiteral("未知帧比较状态");
}

QString stageCompareIssueText(StageCompareIssue issue) {
    switch (issue) {
    case StageCompareIssue::None: return {};
    case StageCompareIssue::MissingBase: return QStringLiteral("基准帧缺测");
    case StageCompareIssue::MissingOther: return QStringLiteral("对比帧缺测");
    case StageCompareIssue::AmbiguousBase: return QStringLiteral("基准帧命中歧义");
    case StageCompareIssue::AmbiguousOther: return QStringLiteral("对比帧命中歧义");
    case StageCompareIssue::ReversedBase: return QStringLiteral("基准帧时间逆序");
    case StageCompareIssue::ReversedOther: return QStringLiteral("对比帧时间逆序");
    case StageCompareIssue::TimestampOverflow: return QStringLiteral("时间差超出有符号范围");
    }
    return QStringLiteral("未知阶段比较状态");
}

QList<VariableComparison> compareVariables(const QList<VariableSample> &base,
                                           const QList<VariableSample> &other) {
    QHash<QString,int> baseIndex,otherIndex;
    QSet<QString> baseDuplicate,otherDuplicate;
    for (int i=0;i<base.size();++i) {
        if (baseIndex.contains(base.at(i).name)) baseDuplicate.insert(base.at(i).name);
        else baseIndex.insert(base.at(i).name,i);
    }
    for (int i=0;i<other.size();++i) {
        if (otherIndex.contains(other.at(i).name)) otherDuplicate.insert(other.at(i).name);
        else otherIndex.insert(other.at(i).name,i);
    }
    QStringList names;
    QSet<QString> seen;
    for (const auto &sample:base) if (!seen.contains(sample.name)) {names.append(sample.name);seen.insert(sample.name);}
    for (const auto &sample:other) if (!seen.contains(sample.name)) {names.append(sample.name);seen.insert(sample.name);}

    QList<VariableComparison> result;
    result.reserve(names.size());
    for (const auto &name:names) {
        VariableComparison row;
        row.name=name;
        const bool hasBase=baseIndex.contains(name),hasOther=otherIndex.contains(name);
        const VariableSample *a=hasBase?&base.at(baseIndex.value(name)):nullptr;
        const VariableSample *b=hasOther?&other.at(otherIndex.value(name)):nullptr;
        if (a) {
            row.type=a->type; row.unit=a->unit; row.version=a->version;
            row.baseValue=a->value; row.baseAvailable=a->available;
        }
        if (b) {
            if (!a) {row.type=b->type;row.unit=b->unit;row.version=b->version;}
            row.otherValue=b->value; row.otherAvailable=b->available;
        }
        if (baseDuplicate.contains(name)) row.issue=VariableCompareIssue::AmbiguousBase;
        else if (otherDuplicate.contains(name)) row.issue=VariableCompareIssue::AmbiguousOther;
        else if (!a) row.issue=VariableCompareIssue::MissingBase;
        else if (!b) row.issue=VariableCompareIssue::MissingOther;
        else if (!a->available) row.issue=VariableCompareIssue::MissingBase;
        else if (!b->available) row.issue=VariableCompareIssue::MissingOther;
        else if (a->type!=b->type) row.issue=VariableCompareIssue::IncompatibleType;
        else if (a->unit!=b->unit) row.issue=VariableCompareIssue::IncompatibleUnit;
        else if (a->version!=b->version) row.issue=VariableCompareIssue::IncompatibleVersion;
        else {
            if (integerType(a->type)) {
                // A comparison is expressed as other minus base.
                const auto exact=integerDifference(b->value,a->value,unsignedType(a->type));
                if (!exact) row.issue=VariableCompareIssue::NonNumeric;
                else {
                    row.delta=*exact;
                    bool ok=false;
                    const auto parsed=row.delta.toDouble(&ok);
                    if (ok && std::isfinite(parsed)) row.numericDelta=parsed;
                }
            } else {
                const auto va=number(a->value),vb=number(b->value);
                if (!va || !vb) row.issue=VariableCompareIssue::NonNumeric;
                else {
                    row.numericDelta=*vb-*va;
                    row.delta=numberText(*row.numericDelta);
                }
            }
        }
        result.append(row);
    }
    return result;
}

QString variableCompareIssueText(VariableCompareIssue issue) {
    switch (issue) {
    case VariableCompareIssue::None: return {};
    case VariableCompareIssue::MissingBase: return QStringLiteral("基准帧缺测");
    case VariableCompareIssue::MissingOther: return QStringLiteral("对比帧缺测");
    case VariableCompareIssue::AmbiguousBase: return QStringLiteral("基准帧变量名重复");
    case VariableCompareIssue::AmbiguousOther: return QStringLiteral("对比帧变量名重复");
    case VariableCompareIssue::IncompatibleType: return QStringLiteral("变量类型不兼容");
    case VariableCompareIssue::IncompatibleUnit: return QStringLiteral("变量单位不兼容");
    case VariableCompareIssue::IncompatibleVersion: return QStringLiteral("变量版本不兼容");
    case VariableCompareIssue::NonNumeric: return QStringLiteral("变量不是可计算的数值");
    }
    return QStringLiteral("未知变量比较状态");
}

} // namespace monitor
