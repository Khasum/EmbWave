#include "condition_spool_dedup.h"

#include <QCryptographicHash>

namespace monitor {

QByteArray ConditionSpoolDedup::fingerprint(const QByteArray &payload) {
    return QCryptographicHash::hash(payload,QCryptographicHash::Sha256);
}

void ConditionSpoolDedup::clear() {
    counts_.clear();
    order_.clear();
}

void ConditionSpoolDedup::remember(const QByteArray &payload) {
    const auto key=fingerprint(payload);
    ++counts_[key];
    order_.enqueue(key);
    while (order_.size()>maxEntries) {
        const auto old=order_.dequeue();
        auto it=counts_.find(old);
        if (it==counts_.end()) continue;
        if (--it.value()<=0) counts_.erase(it);
    }
}

bool ConditionSpoolDedup::contains(const QByteArray &payload) const {
    return counts_.contains(fingerprint(payload));
}

bool ConditionSpoolDedup::take(const QByteArray &payload) {
    const auto key=fingerprint(payload);
    auto it=counts_.find(key);
    if (it==counts_.end()) return false;
    order_.removeOne(key);
    if (--it.value()<=0) counts_.erase(it);
    return true;
}

} // namespace monitor
