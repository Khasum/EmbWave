# M16 真实 Perf 设备验证

## 验证目标

M16 把“采集器能够安全降级”与“设备真实提供 Perf 调度事件”分开验收。只有 `scheduler.supported=true`、存在 `sched_switch` tracepoint，并且 `events_seen` 在运行期间增长，才算真实 Perf 流通过。

## Orin 实测结果

测试设备是 Jetson AGX Orin，Linux `5.10.120-tegra`，AArch64，用户为 `nvidia`。

| 检查 | 结果 |
| --- | --- |
| `perf_event_paranoid` | `2` |
| `kptr_restrict` | `1` |
| `/sys/kernel/tracing` | 存在 |
| `sched_switch/format` | 不存在 |
| `sched_switch/id` | 不存在 |
| `debugfs/tracing` | 不存在 |
| ARM64 `PERF_COUNT_SW_CPU_CLOCK` | `EPERM` |
| ARM64 `PERF_TYPE_TRACEPOINT` | `EPERM` |
| collector `--scheduler perf` | 保持基础快照并报告不可用 |

`perf_event_open` 探针使用静态 ARM64 交叉编译程序在 Orin 上直接执行。软件计数器和 tracepoint 计数器均返回 `errno=13 (Permission denied)`。这与 tracefs 中没有 `sched_switch` 描述文件共同构成阻断证据。

## 复现

在目标设备上运行采集器能力探测。命令会输出 JSON，并把不可用能力标记为 `blocked`，不会把降级采集误报为通过。

```sh
python3 tests/m16_perf_capability.py /path/to/embwave-collector
```

在具备 tracepoint 和权限的设备上，期望结果至少满足以下条件。

```text
status=verified
tracefs[].sched_switch_format=true
collector.scheduler.supported=true
collector.scheduler.events_seen>0
collector.scheduler.lost_events=0  # 若为非零，必须同时记录丢失率和原因
```

## 通过门槛

正式 Perf 验收需要在有能力的 Linux 设备上连续运行至少 10 分钟，覆盖多个 CPU，并记录 `events_seen`、`lost_events`、`parse_errors`、采集器 CPU、RSS、采样抖动和业务输出。还要用 `perf_event_paranoid`、tracefs 路径和实际权限记录复现环境。

当前 Orin 没有满足这些条件，因此 M16 只完成了阻断诊断和安全降级验证。不能用 Orin 的 loopback TCP 结果替代真实 Perf 事件流。
