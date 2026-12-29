#include "system_tracks.h"

#include <cstdio>

using namespace monitor;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr,"system tracks assertion at %d: %s\n",__LINE__,#x); return 1; } } while(false)

int main()
{
    Device device;
    device.intervalMs=100;
    device.deviceNs=300000000;
    device.receivedNs=310000000;
    device.cpuHistory={10.0,20.0,missingReading,40.0};
    device.memoryHistory={1.0,1.1,1.2,1.3};
    device.rxHistory={2.0,3.0,4.0,5.0};
    device.txHistory={5.0,4.0,3.0,2.0};
    device.collectorCpu=1.5;
    device.collectorMiB=12.0;
    device.coreHistories.insert("0",{1.0,2.0});
    device.cpuComplete=false;
    const auto tracks=makeResourceTracks(device);
    CHECK(tracks.size()==7);
    CHECK(tracks.first().precision==TrackPrecision::InferredCadence);
    CHECK(tracks.first().points.size()==4);
    CHECK(tracks.first().points.at(0).deviceNs==0);
    CHECK(!tracks.first().points.at(2).valid);
    CHECK(resourcePrecisionText(TrackPrecision::InferredCadence).contains("推算"));

    const auto missing=makeSchedulerTrack({},false);
    CHECK(!missing.supported && missing.status.contains("未提供") && missing.precisionHint.contains("不能推断"));
    const auto denied=makeSchedulerTrack({},true,true);
    CHECK(denied.permissionDenied && denied.status.contains("权限"));
    device.scheduler.permissionDenied=true;
    CHECK(makeSchedulerTrack(device).status.contains("权限"));
    device.scheduler.permissionDenied=false;
    SchedulerEvent event;
    event.startNs=100;
    event.endNs=250;
    event.pid=42;
    event.tid=43;
    event.cpu=2;
    event.state="running";
    event.precise=true;
    const auto supported=makeSchedulerTrack({event},true,false);
    CHECK(supported.supported && !supported.permissionDenied);
    CHECK(supported.events.size()==1 && supported.events.first().tid==43);
    CHECK(supported.precisionHint.contains("运行区间来自内核调度事件"));

    const auto time=checkTimeDomains(device);
    CHECK(time.deviceClockAvailable && time.pcReceiptAvailable && !time.intervalComparable);
    CHECK(time.status.contains("样本不足"));
    device.timing.clockSamples=20;
    device.timing.spanSec=40;
    const auto stable=checkTimeDomains(device);
    CHECK(stable.intervalComparable && stable.status.contains("可比较"));
    device.timing.resets=1;
    CHECK(!checkTimeDomains(device).intervalComparable);
    return 0;
}
