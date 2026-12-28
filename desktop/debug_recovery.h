#pragma once

#include "monitor.h"

namespace monitor {

// A debug channel may be rebuilt after the monitoring SSH session reconnects,
// but only for the same process instance and executable image.
struct DebugRecoveryIdentity {
    ProcessKey process;
    QString buildId;

    bool valid() const {
        return process.pid>0 && process.started>0 && !process.bootId.isEmpty() &&
            !buildId.isEmpty();
    }
};

inline bool sameDebugRecoveryIdentity(const DebugRecoveryIdentity &expected,
                                      const DebugRecoveryIdentity &observed) {
    return expected.valid() && observed.valid() &&
        expected.process == observed.process && expected.buildId == observed.buildId;
}

} // namespace monitor
