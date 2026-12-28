#pragma once

#include <QByteArray>
#include <QHash>
#include <QQueue>

namespace monitor {

// Keeps a bounded fingerprint cache for condition segments that already
// arrived on the live channel. A later spool GET can therefore recover only
// segments that were not written while the live channel was connected.
class ConditionSpoolDedup final {
public:
    void clear();
    void remember(const QByteArray &payload);
    bool contains(const QByteArray &payload) const;
    bool take(const QByteArray &payload);

private:
    static constexpr int maxEntries=1024;
    static QByteArray fingerprint(const QByteArray &payload);
    QHash<QByteArray,int> counts_;
    QQueue<QByteArray> order_;
};

} // namespace monitor
