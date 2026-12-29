# M14.5 Perf ring 事件流与扰动验证

## 验证范围

本阶段验证 Perf ring buffer 的真实事件流前置条件、采集器短时基线和不可用时的降级开销。合成 `PERF_RECORD_SAMPLE`、`PERF_RECORD_LOST` 记录的解析单测由 M14.5 单测提交覆盖，本文件只记录设备侧证据。

## WSL2 能力检查

环境为 Linux 6.6.87.2-microsoft-standard-WSL2，x86_64。

| 项目 | 结果 |
| --- | --- |
| `kernel.perf_event_paranoid` | `2` |
| `sched_switch` tracepoint ID | 不存在或不可读 |
| `trace_pipe` | 不存在 |
| `perf` 命令 | 未安装 |
| 最小软件事件 `perf_event_open` | `errno=13 Permission denied` |

最小探针尝试打开当前进程的 `PERF_COUNT_SW_CPU_CLOCK`，即使不依赖 `sched_switch` 也被内核拒绝。因此 WSL2 不能证明真实 ring 的 mmap、head/tail 消费和内核事件写入路径。

## Orin 能力检查

环境为 Linux 5.10.120-tegra，AArch64。

| 项目 | 结果 |
| --- | --- |
| `kernel.perf_event_paranoid` | `2` |
| `sched_switch` tracepoint ID | 不存在 |
| `trace_pipe` | 不存在 |
| `perf` 命令 | 未安装 |
| 当前采集器 ARM64 构建 | 通过 |
| `scheduler_test` | 通过 |
| `--scheduler perf` 短测 | 返回 `supported=false` 和 `perf sched_switch tracepoint 不可用` |

Orin 当前内核没有提供本后端所需的 tracepoint 文件，不能把 `/proc/schedstat` 计数转换成线程运行区间，也不能把普通快照当作真实 ring 事件流。

## WSL2 短时扰动对照

命令使用当前 M14.5 采集器、`--system-only`、500 ms 周期和 6 帧样本。表中 `sample_us` 为中位数，`off` 表示关闭调度事件，`perf` 表示尝试启动 Perf 后端并走能力降级路径。

| 模式 | 中位数 `sample_us` | 最大 `sample_us` | 中位数 `cpu_pct` | 峰值 RSS | 结果 |
| --- | ---: | ---: | ---: | ---: | --- |
| `off` | 321.5 | 20,229 | 0 | 4,521,984 | 普通采集 |
| `perf` | 350.5 | 19,888 | 0 | 4,521,984 | tracepoint 不可用，安全降级 |

该短测只量化 WSL2 上的失败探测开销，不能代表真实 Perf ring 事件流的 CPU、内存、丢失率或业务延迟扰动。两次运行均未产生调度事件，`lost_events`、`parse_errors` 和 `events_seen` 为零。

## Orin 短时失败探测对照

在 Orin 上使用 500 ms 周期和 3 帧样本运行同一脚本。Perf tracepoint 不可用，因此这组数据只描述失败探测路径。

| 模式 | 中位数 `sample_us` | 最大 `sample_us` | 中位数 `cpu_pct` | 峰值 RSS | 结果 |
| --- | ---: | ---: | ---: | ---: | --- |
| `off` | 1,253 | 1,373 | 0.0 | 1,413,120 | 普通采集 |
| `perf` | 1,534 | 1,598 | 1.0007 | 1,454,080 | tracepoint 不可用，安全降级 |

相对这次 Orin 基线，失败探测路径的 `sample_us` 中位数增加约 22.426%，峰值 RSS 增加约 2.899%。两种模式都没有产生调度事件。

## 真实事件流验收条件

在具备以下条件的 Linux 设备上补测后，才能宣称真实 ring 事件流支持。

1. `/sys/kernel/tracing/events/sched/sched_switch/id` 或 debugfs 等价路径可读。
2. `perf_event_open` 允许 `PERF_TYPE_TRACEPOINT`，并允许每 CPU ring mmap。
3. 运行采集器时 `supported=true`，事件计数持续增长，`events` 时间戳单调。
4. 通过高负载对照记录采集器 CPU、RSS、业务吞吐、业务周期和 `lost_events`。
5. 人为扩大事件负载后，`PERF_RECORD_LOST` 能进入累计丢失计数，并且采集器不会崩溃。

在 WSL2 和当前 Orin 均不满足第 1、2 项之前，M14.5 只验收合成记录解析、跨 CPU 排序、权限降级和失败路径开销。
