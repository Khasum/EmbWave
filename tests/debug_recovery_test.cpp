#include "debug_recovery.h"

#include <QCoreApplication>
#include <QDebug>

using namespace monitor;

int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    const DebugRecoveryIdentity expected{{"boot-a",42,1001},"build-a"};
    if (!sameDebugRecoveryIdentity(expected,{{"boot-a",42,1001},"build-a"})) return 1;
    if (sameDebugRecoveryIdentity(expected,{{"boot-a",43,1001},"build-a"})) return 2;
    if (sameDebugRecoveryIdentity(expected,{{"boot-a",42,1002},"build-a"})) return 3;
    if (sameDebugRecoveryIdentity(expected,{{"boot-b",42,1001},"build-a"})) return 4;
    if (sameDebugRecoveryIdentity(expected,{{"boot-a",42,1001},"build-b"})) return 5;
    if (sameDebugRecoveryIdentity(expected,{{"boot-a",42,1001},QString()})) return 6;
    qInfo("PASS debug recovery identity gate");
    return 0;
}
