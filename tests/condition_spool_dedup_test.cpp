#include "condition_spool_dedup.h"

#include <cstdio>

using monitor::ConditionSpoolDedup;

#define CHECK(condition) do { \
    if (!(condition)) { std::fprintf(stderr,"condition spool dedup assertion at %d: %s\n",__LINE__,#condition); return 1; } \
} while (false)

int main() {
    {
        ConditionSpoolDedup dedup;
        const QByteArray first="{\"triggerNs\":\"1\"}";
        const QByteArray second="{\"triggerNs\":\"2\"}";
        CHECK(!dedup.contains(first));
        dedup.remember(first);
        dedup.remember(first);
        dedup.remember(second);
        CHECK(dedup.contains(first));
        CHECK(dedup.take(first));
        CHECK(dedup.contains(first));
        CHECK(dedup.take(first));
        CHECK(!dedup.contains(first));
        CHECK(dedup.take(second));
        CHECK(!dedup.take(second));
        dedup.remember(first);
        for (int i=0;i<1023;++i) dedup.remember(QByteArray::number(i));
        CHECK(dedup.contains(first));
    }
    {
        ConditionSpoolDedup dedup;
        for (int i=0;i<1100;++i)
            dedup.remember(QByteArray::number(i));
        CHECK(!dedup.contains(QByteArray::number(0)));
        CHECK(dedup.contains(QByteArray::number(1099)));
        for (int i=76;i<1100;++i) CHECK(dedup.take(QByteArray::number(i)));
        CHECK(!dedup.take(QByteArray::number(1099)));
    }
    return 0;
}
