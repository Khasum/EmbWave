#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <vector>

namespace embwave::point {

enum class ConditionComparator : uint8_t {
    Above = 1,
    Below = 2,
    CrossAbove = 3,
    CrossBelow = 4,
    Equal = 5
};

enum class ConditionState : uint8_t {
    Idle = 0,
    Warming = 1,
    Waiting = 2,
    PostTrigger = 3,
    Completed = 4,
    Aborted = 5
};

struct ConditionRule {
    std::string tag;
    size_t fieldIndex=0;
    ConditionComparator comparator=ConditionComparator::CrossAbove;
    double threshold=0;
    uint64_t preWindowNs=0;
    uint64_t postWindowNs=0;
    bool repeat=false;
    uint64_t cooldownNs=0;
    size_t historyCapacity=4096;
    size_t historyBytes=4*1024*1024;
    size_t segmentCapacity=65536;
};

struct ConditionSample {
    uint64_t deviceNs=0;
    std::optional<double> value;
    // The serialized PointJson row, retained so a completed segment can be
    // forwarded without re-reading the target process or reformatting values.
    std::string payload;
};

struct ConditionSegment {
    ConditionRule rule;
    std::vector<ConditionSample> samples;
    uint64_t triggerNs=0;
    uint64_t firstNs=0;
    uint64_t lastNs=0;
    bool preWindowComplete=false;
    bool postWindowComplete=false;
    bool interrupted=false;
    uint64_t missingConditions=0;
    uint64_t conflicts=0;
    std::string reason;
};

class ConditionCapture final {
public:
    using SegmentCallback = std::function<void(const ConditionSegment &)>;

    bool configure(const ConditionRule &rule,SegmentCallback callback={},
                   std::string *error=nullptr);
    bool arm(std::string *error=nullptr);
    std::optional<ConditionSegment> push(const ConditionSample &sample,
                                         std::string *error=nullptr);
    std::optional<ConditionSegment> finish(
        const std::string &reason="用户停止");
    std::optional<ConditionSegment> abort(
        const std::string &reason="设备退出");
    void reset();

    ConditionState state() const { return state_; }
    const ConditionRule &rule() const { return rule_; }
    size_t historySize() const { return history_.size(); }
    size_t historyBytes() const { return historyBytes_; }
    uint64_t conflicts() const { return conflicts_; }
    uint64_t ignoredCooldown() const { return ignoredCooldown_; }
    uint64_t completed() const { return completed_; }
    uint64_t triggerCount() const { return triggerCount_; }
    uint64_t missingConditions() const { return missingConditions_; }
    const std::string &lastError() const { return lastError_; }

private:
    bool condition(const ConditionSample &sample) const;
    bool inCooldown(uint64_t deviceNs) const;
    void updateWarmState();
    void appendHistory(const ConditionSample &sample);
    std::optional<ConditionSegment> complete(bool postComplete,bool interrupted,
                                             const std::string &reason);
    void report(const std::optional<ConditionSegment> &segment) const;
    static bool validComparator(ConditionComparator comparator);

    ConditionRule rule_{};
    ConditionState state_=ConditionState::Idle;
    std::deque<ConditionSample> history_;
    std::vector<ConditionSample> active_;
    SegmentCallback callback_;
    std::optional<double> previous_;
    bool configured_=false;
    bool armed_=false;
    uint64_t triggerNs_=0;
    uint64_t postDeadlineNs_=0;
    uint64_t lastTriggerNs_=0;
    size_t historyBytes_=0;
    uint64_t conflicts_=0;
    uint64_t segmentConflicts_=0;
    uint64_t ignoredCooldown_=0;
    uint64_t completed_=0;
    uint64_t triggerCount_=0;
    uint64_t missingConditions_=0;
    std::string lastError_;
};

// Produces a self-describing JSON frame compatible with the desktop
// ConditionJson decoder. The function does not add an outer transport length.
std::string encodeConditionSegment(const ConditionSegment &segment);

} // namespace embwave::point
