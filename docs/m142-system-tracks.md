# M14.2 系统资源轨道、时间域检查与调度能力诊断

## 交付范围

M14.2 在调试工作区增加系统资源页，并把资源数据的时间来源、完整性和精度单独展示。当前系统快照已经提供整机 CPU、分核 CPU、内存、网络收发和采集器自身 CPU/RSS，M14.2 将这些历史序列投影为可检查的资源轨道。

CPU 调度部分先实现能力诊断和事件模型。只有获得内核调度事件证据时才显示线程运行区间。没有 `sched_switch` 或等价 perf 数据时，界面明确显示不可用，不把业务阶段耗时解释成 CPU 实际运行时间。

## 功能

### 系统资源轨道

- 在调试工作区的「数据视图」增加「系统资源」页。
- 显示整机 CPU、已用内存、网络 RX/TX、每个逻辑核心和采集器 CPU/RSS。
- 每条轨道显示当前值、样本数、范围、完整性和说明。
- 保留缺测值，不用零填充。
- 资源历史使用已有 `Device` 有界历史，不改变采样周期，也不额外读取设备。
- 历史数组没有逐点原始时间戳时，时间位置按设备采样周期推算，并显示“按采样周期推算”。采集器当前值使用设备单调时间戳和 PC 收包时间。

### CPU 调度能力

- `SchedulerEvent` 和 `SchedulerTrack` 模型区分运行区间、CPU、PID/TID、来源和精度。
- 无调度事件源时显示“当前设备未提供 CPU 调度事件”。
- 权限不足时显示“CPU 调度事件权限不足”。
- 已启用但时间窗为空时不把空轨道解释为线程没有运行。
- 调度轨道说明与业务阶段轨道分开，禁止用业务经过时间推断运行、就绪或阻塞状态。

### 时间域检查

- 设备 `CLOCK_MONOTONIC`、PC 收包单调时钟和 `CLOCK_MONOTONIC_RAW` 分开保存。
- 检查设备时间、PC 到达时间和 RAW 时间的单调性、重复、倒退和目标周期缺口。
- 在至少 7 个连续样本且跨度达到 30 秒后才报告稳定钟速漂移。
- 设备时间与 PC 收包时间只比较区间和斜率，不比较绝对 epoch。
- 64 位整数纳秒超过 double 的精确整数范围时提示使用相对时间或整数微秒。
- 资源页显示时间域状态、设备跨度、样本数、漂移估计和精度提示。

## 架构

```text
LiveModel::Device
   ├── cpuHistory / coreHistories / memoryHistory / rxHistory / txHistory
   ├── deviceNs / receivedNs / rawNs / TimingStats
   └── process and collector metrics
            │
            ├── makeResourceTracks → ResourceTrackPanel
            ├── checkTimeDomains   → 时间域状态与精度提示
            └── SchedulerTrack     → 调度事件能力与证据状态
```

`desktop/system_tracks.{h,cpp}` 是资源和调度模型，`desktop/time_domain.{h,cpp}` 是独立的时间域检查模型，`desktop/resource_track_panel.{h,cpp}` 是调试工作区界面。模型不修改业务数据，也不把 PC 收包时间改写成设备事件时间。

## Orin 能力核对

测试目标为 Jetson Orin，目标信息如下。

- Linux `5.10.120-tegra`，AArch64
- `/proc/schedstat` 可读，版本 15
- `/proc/sched_debug` 可读
- `clocksource` 为 `arch_sys_counter`
- `CLK_TCK` 为 100，进程 CPU tick 约为 10 ms 粒度
- `perf_event_paranoid=2`
- `sched_switch` tracefs format 文件不可读
- `perf` 命令未安装

因此当前 Orin 只能作为资源快照和时间域诊断目标，不能把 `/proc/schedstat` 累计计数冒充逐次 `sched_switch` 事件。真实调度区间需要受支持的 tracefs、perf 或等价内核事件后端，并且必须记录权限、丢失计数和时间精度。

## 测试

Windows 新增以下测试。

- `system_tracks` 验证资源轨道、缺测、推算时间精度和调度能力状态。
- `time_domain` 验证时间单调性、重复/倒退、周期缺口、漂移和 double 精度提示。
- `resource_track_panel` 验证系统资源页、时间域状态和调度不可用提示。

WSL2 使用现有采集器回归，桌面端 Qt 测试继续在 Windows 构建执行。Orin 只做短时能力核对，未将调度事件不可用外推为系统长期结论。

## 使用边界

- 资源历史长度沿用 `Device` 的有界窗口，不能恢复已经淘汰的原始样本。
- 资源轨道的“按采样周期推算”不是逐点硬件时间戳，存在跳周期时必须结合缺测和 TimingStats 解读。
- PC 收包时间适合诊断链路排队，不适合与设备事件直接计算因果顺序。
- 没有调度事件证据时，不能从高业务延迟直接断言被抢占、锁等待或 CPU 就绪队列拥塞。
