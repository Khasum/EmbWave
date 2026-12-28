#pragma once

#include "frame_history.h"

#include <QList>
#include <QStringList>
#include <optional>

namespace monitor {

// A frame can still be rendered when some stages are unavailable.  The
// top-level issue describes why the two rows cannot be aligned at all.
enum class FrameCompareIssue {
    None,
    EmptyFrame,
    ShapeMismatch,
    ZeroMissing,
    ZeroAmbiguous,
    TimestampOverflow
};

enum class StageCompareIssue {
    None,
    MissingBase,
    MissingOther,
    AmbiguousBase,
    AmbiguousOther,
    ReversedBase,
    ReversedOther,
    TimestampOverflow
};

struct FrameStageComparison {
    QString tag;
    // Offset from the selected zero lane in each frame.  A missing optional
    // value means that this stage could not be measured.
    std::optional<qint64> baseOffsetNs;
    std::optional<qint64> otherOffsetNs;
    std::optional<qint64> offsetDeltaNs; // otherOffsetNs - baseOffsetNs
    // Duration from the preceding stage.  Stage zero has no phase duration.
    std::optional<qint64> baseDurationNs;
    std::optional<qint64> otherDurationNs;
    std::optional<qint64> durationDeltaNs; // otherDurationNs - baseDurationNs
    StageCompareIssue issue=StageCompareIssue::None;
};

struct FrameComparison {
    quint64 baseId=0;
    quint64 otherId=0;
    int zeroLane=-1;
    FrameCompareIssue issue=FrameCompareIssue::None;
    QList<FrameStageComparison> stages;

    // True only when the rows can be aligned and every stage has a usable,
    // unambiguous timestamp.  Partial comparisons remain available through
    // stages even when this returns false.
    bool valid() const;
};

FrameComparison compareFrames(const QStringList &tags,
                              const FrameRow &base,
                              const FrameRow &other,
                              int zeroLane);

QString frameCompareIssueText(FrameCompareIssue issue);
QString stageCompareIssueText(StageCompareIssue issue);

// Values are deliberately detached from PointField and PointEvent.  This
// keeps the comparison model usable for DWARF snapshots and for future
// protocol versions that provide an explicit unit or schema version.
struct VariableSample {
    QString name;
    QString type;
    QString unit;
    QString version;
    QString value;
    bool available=true;
};

enum class VariableCompareIssue {
    None,
    MissingBase,
    MissingOther,
    AmbiguousBase,
    AmbiguousOther,
    IncompatibleType,
    IncompatibleUnit,
    IncompatibleVersion,
    NonNumeric
};

struct VariableComparison {
    QString name;
    QString type;
    QString unit;
    QString version;
    QString baseValue;
    QString otherValue;
    QString delta;
    std::optional<double> numericDelta;
    bool baseAvailable=false;
    bool otherAvailable=false;
    VariableCompareIssue issue=VariableCompareIssue::None;
};

QList<VariableComparison> compareVariables(const QList<VariableSample> &base,
                                           const QList<VariableSample> &other);
QString variableCompareIssueText(VariableCompareIssue issue);

} // namespace monitor
