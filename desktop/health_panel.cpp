#include "health_panel.h"
#include "monitor.h"
#include "sample_period.h"

#include <QFrame>
#include <QGridLayout>
#include <QLabel>
#include <QVBoxLayout>

namespace monitor {
namespace {

QLabel *line(const char *name, const QString &text = {}) {
    auto *label = new QLabel(text);
    label->setObjectName(name);
    label->setTextFormat(Qt::PlainText);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    label->setWordWrap(true);
    return label;
}

QString number(double n, const QString &unit = {}, int precision = 2) {
    return std::isfinite(n) ? QString::number(n, 'f', precision) + unit : QStringLiteral("—");
}

QString ppm(double n) {
    if (!std::isfinite(n)) return "—";
    return (n >= .5 ? QStringLiteral("+") : QString()) + number(n, " ppm", 0);
}

QString reasons(const ScanCounts &c) {
    QStringList text;
    const auto add = [&](const char *title, quint64 count) {
        if (count) text << QString::fromUtf8(title) + " " + QString::number(count);
    };
    add("读取时消失", c.vanished);
    add("权限受限", c.denied);
    add("读取失败", c.readError);
    add("格式异常", c.malformed);
    add("超出上限", c.capped);
    add("重复 PID", c.duplicate);
    add("扫描失败帧", c.scanFailed);
    add("采集器缺失帧", c.selfMissing);
    return text.join("   ·   ");
}

} // namespace

HealthPanel::HealthPanel(QWidget *parent) : QWidget(parent) {
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0,0,0,0);
    layout->setSpacing(8);
    collector_ = line("collectorHealth");
    collector_->setToolTip("CPU 按单核计算，大小为当前快照的 Protobuf 载荷。\n"
                           "跳过和丢弃由采集器报告。界面合并只替换中间画面，后台仍更新历史。\n"
                           "累计值以采集会话为单位，暂停显示时此处仍更新。");
    layout->addWidget(collector_);
    auto *panel = new QFrame;
    panel->setObjectName("panel");
    auto *grid = new QGridLayout(panel);
    grid->setHorizontalSpacing(14);
    grid->setVerticalSpacing(5);
    auto *title = line("section", "采样与到达");
    cadence_ = line("muted");
    grid->addWidget(title,0,0);
    grid->addWidget(cadence_,0,1,1,4);
    const QStringList headers{"观测点","平均周期","P95 绝对偏差","最大绝对偏差","长间隔累计"};
    for (int i = 0; i < headers.size(); ++i) {
        auto *header = line("muted", headers[i]);
        header->setWordWrap(false);
        if (i) header->setAlignment(Qt::AlignRight);
        grid->addWidget(header,1,i);
        grid->setColumnStretch(i, i ? 5 : 4);
    }
    for (int i = 0; i < 2; ++i) {
        grid->addWidget(line("point", i ? "PC 到达" : "设备采样"), i+2, 0);
        for (int j = 0; j < 4; ++j) {
            auto *value = values_[i][j] = line("periodValue");
            value->setWordWrap(false);
            value->setAlignment(Qt::AlignRight);
            grid->addWidget(value, i+2, j+1);
        }
    }
    clock_ = line("clockRate");
    reference_ = line("clockReference");
    grid->addWidget(clock_,4,0,1,5);
    grid->addWidget(reference_,5,0,1,5);
    panel->setToolTip(
        "周期按最近 60 个相邻间隔计算，偏差取与目标周期之差的绝对值。\n"
        "长间隔 ≥ 1.5 倍目标，设备侧还包括跳周期。PC 连续到达 < 0.5 倍目标。\n"
        "钟速以最近最多 121 帧估算，正值表示前者走得更快，10000 ppm 约为 1%。\n"
        "RAW 为 Linux 原始单调时钟。MAD 是配对估计的中位绝对偏差。\n"
        "传输排队会影响估计。此处不测绝对时差，不修改系统时钟。");
    layout->addWidget(panel);
    process_ = line("processHealth");
    reasons_ = line("scanReasons");
    metadata_ = line("scanMetadata");
    process_->setToolTip("进程在遍历时消失或不可见会造成名单不完整，不能据此判断退出。\n"
                         "UID 或已请求的路径不可读只影响元数据，不计入跳过行。");
    for (auto *item : {process_, reasons_, metadata_}) layout->addWidget(item);
    layout->addWidget(line("section", "连接事件"));
}

void HealthPanel::refresh(const Device &d) {
    collector_->setText(!d.sequence ? QStringLiteral("等待首份有效快照") :
        QString("%1  %2   ·   PID %3   ·   CPU %4   ·   RSS %5   ·   采样 %6   ·   快照 %7\n"
                "采集器 v%11    ·    会话累计    跳过周期 %8    丢弃快照 %9    界面合并 %10")
        .arg(d.online ? "实时" : "最后收到", d.lastSample.toString("HH:mm:ss"))
        .arg(d.collectorPid).arg(number(d.collectorCpu,"%"), number(d.collectorMiB," MiB"),
                                number(d.sampleMs," ms"), number(d.payloadBytes/1024.," KiB"))
        .arg(d.skippedIntervals).arg(d.droppedSnapshots).arg(d.coalesced).arg(d.collectorVersion));
    const auto &t = d.timing;
    cadence_->setText(!d.sequence ? "等待采样" :
        QString("目标 %1    ·    最近 %2 个间隔    ·    PC 连续到达累计 %3")
            .arg(intervalText(d.intervalMs)).arg(t.device.count).arg(t.bursts));
    for (int i = 0; i < 2; ++i) {
        const auto &p = i ? t.arrival : t.device;
        const auto &row = values_[i];
        row[0]->setText(number(p.meanMs, " ms"));
        row[1]->setText(number(p.p95Ms, " ms"));
        row[2]->setText(number(p.maxMs, " ms"));
        row[3]->setText(d.sequence ? QString::number(i ? t.arrivalGaps : t.deviceGaps) : "—");
    }
    const bool ready = std::isfinite(t.driftPpm);
    clock_->setText(ready ?
        QString("设备相对 PC 钟速    %1    ·    MAD %2    ·    %3 帧 / %4")
            .arg(ppm(t.driftPpm), number(t.driftMadPpm, " ppm", 0)).arg(t.clockSamples)
            .arg(number(t.spanSec," s",1)) :
        QString("设备相对 PC 钟速    —    ·    需连续观测至少 30 秒，已记录 %1")
            .arg(number(t.spanSec," s",1)));
    reference_->setText(ready && !std::isfinite(t.monoVsRawPpm)
        ? QStringLiteral("RAW 时钟对照不可用")
        : QString("设备相对 RAW    %1    ·    RAW 相对 PC    %2")
            .arg(ppm(t.monoVsRawPpm),ppm(t.rawVsPcPpm)));
    const auto &h = d.processHealth;
    const auto when = h.lastIncomplete.isValid() ? h.lastIncomplete.toString("HH:mm:ss") : "—";
    process_->setText(!d.sequence ? "进程名单    等待采样" : h.disabled ? "进程名单    仅系统指标，未扫描进程" :
        QString("进程名单    %1    ·    本帧跳过 %2 行    ·    累计缺测 %3 帧 / %4 行    ·    最近 %5")
            .arg(d.processesComplete ? "完整" : "部分缺测").arg(d.skippedProcesses)
            .arg(h.incomplete).arg(h.skipped).arg(when));
    const bool scanning = d.sequence && !h.disabled;
    reasons_->setVisible(scanning);
    metadata_->setVisible(scanning && h.available);
    if (!scanning) return;
    if (!h.available) {
        reasons_->setText("采集器未提供缺测原因");
        return;
    }
    const auto current = reasons(h.current);
    const auto total = reasons(h.total);
    QString detail = "累计原因    " + (total.isEmpty() ? QStringLiteral("无") : total);
    if (!current.isEmpty()) detail.prepend("本帧原因    " + current + "\n");
    if (h.unknown) detail += QString("    ·    原因未知 %1 帧").arg(h.unknown);
    reasons_->setText(detail);
    metadata_->setText(QString("元数据缺测    本帧 UID %1 / 路径 %2    ·    累计 UID %3 / 路径 %4")
                       .arg(h.current.uidMissing).arg(h.current.pathMissing)
                       .arg(h.total.uidMissing).arg(h.total.pathMissing));
}

} // namespace monitor
