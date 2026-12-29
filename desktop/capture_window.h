#pragma once

#include <QByteArray>
#include <QList>
#include <QString>
#include <QtGlobal>
#include <deque>
#include <limits>
#include <optional>

namespace monitor {

// A small, transport-neutral state machine for M13.2 conditional capture. It
// is intentionally independent of DWARF and EWREC payload formats so live and
// replay paths can use the same trigger semantics.
enum class CaptureComparator : quint8 {
    Above = 1,
    Below = 2,
    CrossAbove = 3,
    CrossBelow = 4,
    Equal = 5
};

enum class CaptureState : quint8 {
    Idle = 0,
    Warming = 1,
    Waiting = 2,
    PostTrigger = 3,
    Completed = 4,
    Aborted = 5
};

struct CaptureSample {
    quint64 deviceNs=0;
    double value=std::numeric_limits<double>::quiet_NaN();
    QByteArray payload;
};

struct CaptureRule {
    CaptureComparator comparator=CaptureComparator::CrossAbove;
    double threshold=0;
    quint64 preWindowNs=0;
    quint64 postWindowNs=0;
    // A false repeat flag turns the first completed or interrupted segment
    // into a terminal capture. Cooldown is measured from the trigger timestamp.
    bool repeat=false;
    quint64 cooldownNs=0;
    // The ring is bounded independently from the requested time window. A
    // zero capacity is rejected by configure().
    qsizetype historyCapacity=4096;
    // The active pre/post segment has its own bound so a long post-window
    // cannot grow without limit at a high event rate.
    qsizetype segmentCapacity=65536;
};

struct CaptureSegment {
    QList<CaptureSample> samples;
    quint64 triggerNs=0;
    quint64 firstNs=0;
    quint64 lastNs=0;
    quint64 preRequestedNs=0;
    quint64 postRequestedNs=0;
    bool preWindowComplete=false;
    bool postWindowComplete=false;
    bool interrupted=false;
    quint64 missingConditions=0;
    QString reason;
};

class CaptureWindow final {
public:
    CaptureWindow() = default;
    explicit CaptureWindow(const CaptureRule &rule) { configure(rule); }

    bool configure(const CaptureRule &rule);
    bool arm();
    void disarm();
    // Returns a completed segment only on the sample that closes its post
    // window. A trigger that cannot close yet returns std::nullopt.
    std::optional<CaptureSegment> push(const CaptureSample &sample);
    // Device exit or transport loss terminate an active post-window and mark
    // the segment interrupted. A user can use finish() for a partial but
    // non-error stop.
    std::optional<CaptureSegment> abort(const QString &reason);
    std::optional<CaptureSegment> finish();
    void cancel(const QString &reason=QStringLiteral("已取消"));
    void reset();

    CaptureState state() const { return state_; }
    const CaptureRule &rule() const { return rule_; }
    qsizetype historySize() const { return history_.size(); }
    quint64 conflicts() const { return conflicts_; }
    quint64 ignoredCooldown() const { return ignoredCooldown_; }
    quint64 completed() const { return completed_; }
    quint64 triggerCount() const { return triggerCount_; }
    quint64 missingConditions() const { return missingConditions_; }
    quint64 lastDeviceNs() const { return history_.empty()?0:history_.back().deviceNs; }
    const QString &lastError() const { return lastError_; }

private:
    bool condition(const CaptureSample &sample) const;
    bool inCooldown(quint64 deviceNs) const;
    void updateWarmState();
    void appendHistory(const CaptureSample &sample);
    std::optional<CaptureSegment> finish(bool postComplete,bool interrupted,
                                         const QString &reason);

    CaptureRule rule_{};
    CaptureState state_=CaptureState::Idle;
    std::deque<CaptureSample> history_;
    QList<CaptureSample> active_;
    double previousValue_=0;
    bool havePrevious_=false;
    bool configured_=false;
    bool armed_=false;
    quint64 triggerNs_=0;
    quint64 postDeadlineNs_=0;
    quint64 lastTriggerNs_=0;
    quint64 conflicts_=0;
    quint64 ignoredCooldown_=0;
    quint64 completed_=0;
    quint64 triggerCount_=0;
    quint64 missingConditions_=0;
    QString lastError_;
};

} // namespace monitor
