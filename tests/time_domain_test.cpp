#include "time_domain.h"
#include <cstdio>
#include <cmath>
using namespace monitor;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr,"time domain assertion at %d: %s\\n",__LINE__,#x); return 1; } } while(false)
int main() {
    QList<TimeDomainSample> good;
    for (quint64 i=0;i<10;++i) good.append({1'000'000'000+i*1'000'000,2'000'000'000+i*1'000'100,1'500'000'000+i*1'000'020});
    const auto report=inspectTimeDomains(good,1'000'000);
    CHECK(report.valid() && report.samples==10 && report.deviceMinStepNs==1'000'000);
    CHECK(report.expectedGaps==0 && report.driftAvailable && report.precision.exactInteger);
    CHECK(!canCompareClockDomains(ClockDomainKind::DeviceMonotonic,ClockDomainKind::DeviceRaw));
    CHECK(!canCompareClockDomains(ClockDomainKind::DeviceMonotonic,ClockDomainKind::PcReceipt));
    CHECK(canCompareClockDomains(ClockDomainKind::DeviceMonotonic,ClockDomainKind::PcReceipt,true));
    const auto large=timePrecisionHint(9'007'199'254'740'993ULL);
    CHECK(!large.exactInteger && large.warning.contains("double"));
    auto broken=good;
    broken[4].deviceNs=broken[3].deviceNs;
    broken[6].receivedNs=broken[5].receivedNs-1;
    const auto bad=inspectTimeDomains(broken,1'000'000);
    CHECK(!bad.valid() && !bad.deviceMonotonic && !bad.receivedMonotonic && bad.duplicateDevice==1 && bad.receivedResets==1);
    CHECK(timeDomainWarning(bad).contains("不单调"));
    std::puts("time_domain_test passed");
    return 0;
}
