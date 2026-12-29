# M14.4 Perf ring buffer 调度事件

## 验证目标

M14.4 为调度事件增加可选的 Linux `perf_event_open` 后端。验证重点包括每 CPU ring buffer 能力探测、`sched_switch` tracepoint 读取、`PERF_RECORD_LOST` 统计、权限拒绝和旧采集模式降级。

Perf 后端与 tracefs 后端共用 `SchedulerData`，设备不支持 perf 时仍返回普通系统快照和明确的能力状态。

## WSL2 基线

本轮核对环境为 WSL2 Linux 6.6.87.2，x86_64。

- `perf_event_paranoid=2`
- `/sys/kernel/tracing/events/sched/sched_switch/id` 读取被拒绝
- perf 命令不可用
- 当前环境不能证明 ring buffer 可以成功打开。fresh build-wsl-m144 的采集器全量 CTest 为 22/22 通过，--scheduler perf --format jsonl --count 1 保持普通快照并返回明确能力状态。

因此 WSL2 主要验证无权限降级、协议字段和采集器不崩溃。支持事件的 Linux 内核需要额外完成真实 ring buffer 短测。

## Orin 基线

Orin 为 Linux 5.10.120-tegra，AArch64。

- `perf_event_paranoid=2`
- tracefs 的 `sched_switch` 事件源不可用
- `trace_pipe` 不可用
- perf 命令未安装

当前源码已在 Orin ARM64 原生编译，`scheduler_test` 通过。`--system-only --scheduler perf --format jsonl --count 1` 返回 `backend=perf`、`supported=false` 和 `perf sched_switch tracepoint 不可用`，普通快照仍能输出。`/proc/schedstat` 累计计数不用于构造线程运行区间。真实 ring 事件流尚未在该设备打开。

## 验证清单

- `SchedulerMode::Perf` 在支持、权限拒绝和内核不支持环境下不崩溃
- 每 CPU ring buffer 创建失败时关闭已经创建的文件描述符
- `PERF_RECORD_SAMPLE` 解析设备单调时间、PID/TID、CPU 和 raw tracepoint 数据
- `PERF_RECORD_LOST` 增量进入 `lost_events`
- tracepoint 事件时间逆序进入 `parse_errors`
- 旧设备没有 `Snapshot.scheduler` 时桌面端保持兼容
- `--scheduler off` 不改变旧快照字段
- 目标机不支持 perf 时资源轨道继续刷新

## 使用边界

Perf 后端开启后会增加内核 ring buffer、采样读取和事件解析开销。高吞吐业务设备需要同时记录丢失计数、采集器 CPU、业务吞吐和业务线程延迟。只有在时钟域、权限和丢失计数均有证据时，桌面端才显示线程运行区间。
