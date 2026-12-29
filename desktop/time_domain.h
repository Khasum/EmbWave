#pragma once

#include <QList>
#include <QString>
#include <QtGlobal>

namespace monitor {

enum class ClockDomainKind {
    Unknown,
    DeviceMonotonic,
    DeviceRaw,
    PcReceipt
};

struct TimeDomainSample {
    quint64 deviceNs=0;
    quint64 receivedNs=0;
    quint64 rawNs=0;
};

enum class TimePrecision {
    Unknown,
    ExactNanoseconds,
    IntegerNanoseconds,
    Microseconds,
    Milliseconds
};

struct PrecisionHint {
    TimePrecision precision=TimePrecision::Unknown;
    QString displayUnit;
    QString warning;
    bool exactInteger=true;
};

struct TimeDomainReport {
    int samples=0;
    bool deviceMonotonic=true;
    bool receivedMonotonic=true;
    bool rawAvailable=false;
    bool rawMonotonic=true;
    int deviceResets=0;
    int receivedResets=0;
    int rawResets=0;
    int duplicateDevice=0;
    int duplicateReceived=0;
    int duplicateRaw=0;
    int expectedGaps=0;
    quint64 deviceSpanNs=0;
    quint64 receivedSpanNs=0;
    quint64 rawSpanNs=0;
    quint64 deviceMinStepNs=0;
    quint64 deviceMaxStepNs=0;
    double deviceVsPcPpm=0;
    double deviceVsRawPpm=0;
    double rawVsPcPpm=0;
    bool driftAvailable=false;
    PrecisionHint precision;
    QString warning;
    bool valid() const { return samples>0 && deviceMonotonic && receivedMonotonic; }
};

TimeDomainReport inspectTimeDomains(const QList<TimeDomainSample> &samples,
                                    quint64 expectedPeriodNs=0);
PrecisionHint timePrecisionHint(quint64 epochNs, quint64 spanNs=0);
QString clockDomainName(ClockDomainKind domain);
bool canCompareClockDomains(ClockDomainKind left, ClockDomainKind right,
                            bool calibrated=false);
QString timeDomainWarning(const TimeDomainReport &report);

} // namespace monitor
