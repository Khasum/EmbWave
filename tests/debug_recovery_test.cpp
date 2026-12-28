#include "debug_recovery.h"

#include <QCoreApplication>
#include <QDebug>

using namespace monitor;

// Test-only model of the recovery boundary. The production page deliberately
// keeps the point and Watch subscription state private. This model makes the
// safety contract executable without exposing those controls as an API.
struct RecoveryHarness {
    DebugRecoveryIdentity expected;
    bool readOnlyChannel = false;
    bool pointArmed = false;
    bool watchSubscribed = false;

    void disconnect(const DebugRecoveryIdentity &old) {
        expected = old;
        readOnlyChannel = false;
    }

    bool reconnect(const DebugRecoveryIdentity &observed) {
        if (!sameDebugRecoveryIdentity(expected,observed)) {
            expected = {};
            readOnlyChannel = false;
            pointArmed = false;
            watchSubscribed = false;
            return false;
        }
        expected = {};
        readOnlyChannel = true;
        // A rebuilt channel never carries active subscriptions across a
        // collector/session boundary. Users must explicitly re-confirm them.
        pointArmed = false;
        watchSubscribed = false;
        return true;
    }
};

struct SpoolDiscoveryHarness {
    bool pending = false;
    int discoverRequests = 0;
    int getRequests = 0;

    void schedule() { pending = true; }
    void ready(bool activePoint) {
        if (!activePoint && pending) {
            pending = false;
            ++discoverRequests;
        }
    }
    void chooseSession() { ++getRequests; }
};

int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    const DebugRecoveryIdentity expected{{"boot-a",42,1001},"build-a"};
    if (!sameDebugRecoveryIdentity(expected,{{"boot-a",42,1001},"build-a"})) return 1;
    if (sameDebugRecoveryIdentity(expected,{{"boot-a",43,1001},"build-a"})) return 2;
    if (sameDebugRecoveryIdentity(expected,{{"boot-a",42,1002},"build-a"})) return 3;
    if (sameDebugRecoveryIdentity(expected,{{"boot-b",42,1001},"build-a"})) return 4;
    if (sameDebugRecoveryIdentity(expected,{{"boot-a",42,1001},"build-b"})) return 5;
    if (sameDebugRecoveryIdentity(expected,{{"boot-a",42,1001},QString()})) return 6;

    RecoveryHarness accepted;
    accepted.pointArmed=true;
    accepted.watchSubscribed=true;
    accepted.disconnect(expected);
    if (!accepted.reconnect(expected) || !accepted.readOnlyChannel ||
        accepted.pointArmed || accepted.watchSubscribed) return 7;

    RecoveryHarness pidChanged;
    pidChanged.disconnect(expected);
    if (pidChanged.reconnect({{"boot-a",43,1001},"build-a"}) ||
        pidChanged.readOnlyChannel || pidChanged.pointArmed || pidChanged.watchSubscribed) return 8;

    RecoveryHarness buildChanged;
    buildChanged.disconnect(expected);
    if (buildChanged.reconnect({{"boot-a",42,1001},"build-b"}) ||
        buildChanged.readOnlyChannel || buildChanged.pointArmed || buildChanged.watchSubscribed) return 9;

    SpoolDiscoveryHarness spool;
    spool.schedule();
    spool.ready(true);
    if (!spool.pending || spool.discoverRequests || spool.getRequests) return 10;
    spool.ready(false);
    spool.ready(false);
    if (spool.pending || spool.discoverRequests!=1 || spool.getRequests) return 11;
    spool.chooseSession();
    if (spool.getRequests!=1) return 12;

    qInfo("PASS debug recovery identity gate");
    return 0;
}
