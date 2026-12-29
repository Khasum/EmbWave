#include "resource_track_panel.h"
#include <QApplication>
#include <QLabel>
#include <QTableWidget>
#include <cstdio>
using namespace monitor;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr,"resource panel assertion at %d: %s\n",__LINE__,#x); return 1; } } while(false)
int main(int argc,char **argv) {
    QApplication app(argc,argv);
    ResourceTrackPanel panel;
    Device device;
    device.sequence=4; device.intervalMs=1000; device.deviceNs=40'000'000'000ULL;
    device.receivedNs=41'000'000'000ULL; device.cpuHistory={10,20,30};
    device.memoryHistory={1,2,3}; device.cpuComplete=true;
    device.timing.clockSamples=7; device.timing.spanSec=30;
    panel.refresh(device);
    auto *table=panel.findChild<QTableWidget*>("resourceTracks");
    auto *time=panel.findChild<QLabel*>("resourceTimeStatus");
    auto *scheduler=panel.findChild<QLabel*>("schedulerStatus");
    CHECK(table && table->rowCount()>=2 && time && time->text().contains("可比较") &&
          scheduler && scheduler->text().contains("未提供"));
    CHECK(table->item(0,4)->text().contains("推算"));
    return 0;
}
