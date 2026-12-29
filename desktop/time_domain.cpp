#include "time_domain.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace monitor {
namespace {
constexpr quint64 doubleExactIntegerLimit=quint64(1) << 53;

double ppm(quint64 numerator,quint64 denominator)
{
    if (!denominator) return std::numeric_limits<double>::quiet_NaN();
    return (double(numerator)/double(denominator)-1.0)*1.0e6;
}
}

PrecisionHint timePrecisionHint(quint64 epochNs,quint64 spanNs)
{
    PrecisionHint hint;
    if (!epochNs && !spanNs) return hint;
    const quint64 largest=std::max(epochNs,spanNs);
    if (largest<=doubleExactIntegerLimit) {
        hint.precision=TimePrecision::ExactNanoseconds;
        hint.displayUnit=QStringLiteral("ns");
        hint.exactInteger=true;
        return hint;
    }
    hint.precision=TimePrecision::IntegerNanoseconds;
    hint.displayUnit=QStringLiteral("μs");
    hint.exactInteger=false;
    hint.warning=QStringLiteral("设备时间以 64 位整数纳秒保存。转换为 double 后无法保证纳秒整数精度，显示和统计应使用相对时间或整数微秒。");
    return hint;
}

TimeDomainReport inspectTimeDomains(const QList<TimeDomainSample> &samples,
                                    quint64 expectedPeriodNs)
{
    TimeDomainReport out;
    out.samples=samples.size();
    if (samples.isEmpty()) return out;
    quint64 firstDevice=0,lastDevice=0,firstReceived=0,lastReceived=0;
    quint64 firstRaw=0,lastRaw=0;
    quint64 minStep=std::numeric_limits<quint64>::max();
    quint64 maxStep=0;
    bool first=true;
    QList<quint64> deviceIntervals,receivedIntervals,rawIntervals;
    for (const auto &s:samples) {
        if (first) {
            first=false;
            firstDevice=s.deviceNs; lastDevice=s.deviceNs;
            firstReceived=s.receivedNs; lastReceived=s.receivedNs;
            firstRaw=s.rawNs; lastRaw=s.rawNs;
            out.rawAvailable=s.rawNs!=0;
            continue;
        }
        if (s.deviceNs<=lastDevice) {
            out.deviceMonotonic=false;
            if (s.deviceNs==lastDevice) ++out.duplicateDevice;
            else ++out.deviceResets;
        } else {
            const auto step=s.deviceNs-lastDevice;
            deviceIntervals.append(step);
            minStep=std::min(minStep,step); maxStep=std::max(maxStep,step);
            if (expectedPeriodNs && step>expectedPeriodNs+expectedPeriodNs/2) ++out.expectedGaps;
        }
        if (s.receivedNs<lastReceived) {
            out.receivedMonotonic=false; ++out.receivedResets;
        } else if (s.receivedNs==lastReceived) ++out.duplicateReceived;
        else receivedIntervals.append(s.receivedNs-lastReceived);
        if (out.rawAvailable) {
            if (!s.rawNs) out.rawAvailable=false;
            else if (s.rawNs<=lastRaw) {
                out.rawMonotonic=false;
                if (s.rawNs==lastRaw) ++out.duplicateRaw;
                else ++out.rawResets;
            } else rawIntervals.append(s.rawNs-lastRaw);
        }
        lastDevice=s.deviceNs; lastReceived=s.receivedNs; lastRaw=s.rawNs;
    }
    out.deviceSpanNs=lastDevice-firstDevice;
    out.receivedSpanNs=lastReceived-firstReceived;
    out.rawSpanNs=out.rawAvailable && lastRaw>=firstRaw ? lastRaw-firstRaw : 0;
    if (!deviceIntervals.isEmpty()) {
        out.deviceMinStepNs=minStep; out.deviceMaxStepNs=maxStep;
    }
    if (out.deviceSpanNs && out.receivedSpanNs && out.deviceMonotonic && out.receivedMonotonic) {
        out.deviceVsPcPpm=ppm(out.deviceSpanNs,out.receivedSpanNs);
        out.driftAvailable=true;
    }
    if (out.rawAvailable && out.rawMonotonic && out.rawSpanNs && out.deviceSpanNs) {
        out.deviceVsRawPpm=ppm(out.deviceSpanNs,out.rawSpanNs);
        if (out.receivedSpanNs) out.rawVsPcPpm=ppm(out.rawSpanNs,out.receivedSpanNs);
    }
    out.precision=timePrecisionHint(std::max({lastDevice,lastReceived,lastRaw}),
                                    std::max({out.deviceSpanNs,out.receivedSpanNs,out.rawSpanNs}));
    out.warning=timeDomainWarning(out);
    return out;
}

QString clockDomainName(ClockDomainKind domain)
{
    switch (domain) {
    case ClockDomainKind::DeviceMonotonic:return QStringLiteral("设备 CLOCK_MONOTONIC");
    case ClockDomainKind::DeviceRaw:return QStringLiteral("设备 CLOCK_MONOTONIC_RAW");
    case ClockDomainKind::PcReceipt:return QStringLiteral("PC 收包单调时钟");
    case ClockDomainKind::Unknown:break;
    }
    return QStringLiteral("未知时钟域");
}

bool canCompareClockDomains(ClockDomainKind left,ClockDomainKind right,bool calibrated)
{
    if (left==ClockDomainKind::Unknown || right==ClockDomainKind::Unknown) return false;
    if (left==right) return true;
    return calibrated;
}

QString timeDomainWarning(const TimeDomainReport &report)
{
    QStringList warnings;
    if (!report.samples) warnings.append(QStringLiteral("没有可用于时间域检查的样本"));
    if (!report.deviceMonotonic) warnings.append(QStringLiteral("设备时间不单调，已检测到重复或倒退"));
    if (!report.receivedMonotonic) warnings.append(QStringLiteral("PC 收包时间倒退，不能直接计算到达间隔"));
    if (report.rawAvailable && !report.rawMonotonic) warnings.append(QStringLiteral("RAW 时钟不单调，已停用 RAW 对照"));
    if (report.expectedGaps) warnings.append(QString("检测到 %1 个超过目标周期 1.5 倍的设备时间间隔").arg(report.expectedGaps));
    if (!report.precision.warning.isEmpty()) warnings.append(report.precision.warning);
    return warnings.join(QStringLiteral("；"));
}

} // namespace monitor
