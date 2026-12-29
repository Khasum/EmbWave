# M14.3 CPU 调度事件采集、传输与解码

## 交付目标

M14.3 在 M14.2 的调度能力模型之上增加可选的 Linux CPU 调度事件后端。设备具备 tracefs 时优先读取 `sched_switch`，通过快照协议传输运行区间、能力状态和事件丢失计数。桌面端将事件解码到系统资源页，并把没有证据的设备继续显示为不可用。

调度事件是独立于业务阶段的内核证据。事件缺失、权限不足、缓冲区溢出或解析错误都必须保留为诊断状态，不能用业务经过时间补齐线程运行、就绪或阻塞区间。

## 后端模式

采集器提供可选调度模式。

| 模式 | 行为 |
| --- | --- |
| `off` | 不访问 tracefs 或 perf，默认采集开销和旧版本一致 |
| `auto` | 探测可用后端，优先 tracefs。没有权限或事件源时返回能力状态并继续普通快照 |
| `tracefs` | 打开 `sched_switch` 事件和 `trace_pipe`。启用由本进程完成的事件，退出时关闭；已有启用状态不强行关闭 |
| `perf` | 使用 `perf_event_open` 为每个在线 CPU 创建 `sched_switch` ring buffer。权限、tracepoint 或内核能力不足时明确返回不可用，不回退成伪造事件 |

tracefs 可能位于 `/sys/kernel/tracing` 或 `/sys/kernel/debug/tracing`。后端只读取 `sched_switch`，不读取业务报文或其他进程内存。权限不足、挂载缺失和事件文件不可读会进入能力状态，不会使整机资源采集失败。

## 事件语义

每次 `sched_switch` 先结束该 CPU 上一个线程的运行区间，再开始下一个线程的区间。区间字段使用设备 `CLOCK_MONOTONIC` 域。

- `start_ns` 和 `end_ns` 是运行区间边界
- `pid` 与 `tid` 当前对应调度事件中的任务 ID
- `cpu` 是内核 CPU 编号
- `comm` 是事件中的短任务名
- `state` 当前为 `running`
- `source` 标记为 `tracefs:sched_switch`

第一个被观察到的线程只有开始时间，不能凭空补出它的前置运行起点。快照窗口结束时尚未再次切出的线程也不会被扩展到未来时间。桌面端对这种边界保持缺测提示。

## 协议

`Snapshot.scheduler` 是可选字段。旧采集器省略该字段时，Windows 上位机保持 M14.2 的不可用状态。

| 字段 | 含义 |
| --- | --- |
| `backend` | `off`、`tracefs`、`perf` 或 `auto` |
| `supported` | 后端已经成功打开事件源 |
| `permission_denied` | 事件或 trace pipe 因权限被拒绝 |
| `lost_events` | 当前采集会话累计的 tracefs per-CPU overrun、超长行、读错误或事件窗口上限导致的缺失 |
| `parse_errors` | 当前采集会话累计的无法解析 trace 行或时间倒退 |
| `events_seen` | 当前采集会话累计已读到的 sched_switch 行数 |
| `events` | 运行区间数组 |
| `status` | 面向用户的能力和错误说明 |

协议使用 proto2 可选字段，未知字段由旧上位机忽略。桌面端对事件数量、字符串长度、CPU 范围和区间逆序进行校验，异常帧被拒绝并保留原有连接。

## 丢失统计

丢失统计分为三类。

1. tracefs per-CPU `stats` 中的 `overrun` 增量
2. 读取管道时的超长行、读错误和超过单帧事件上限
3. 解析失败或事件时间倒退

桌面端同时显示会话累计的 `lost_events`、`parse_errors` 和 `events_seen`。`events` 数组仍只包含当前采样批次。只要累计丢失或解析错误增加，调度轨道标记为不完整，时间线不把缺口绘制成连续运行区间。

## 桌面端解码

`LiveModel` 将协议中的 `Scheduler` 解码为设备级 `SchedulerInfo`，系统资源页通过 `SchedulerTrack` 显示后端、能力、事件数量和丢失提示。调度轨道与业务阶段轨道分开展示，事件点击联动使用设备单调时间，不把 PC 收包时间改写为事件时间。

## 测试与平台证据

- `scheduler_test` 使用标准 ftrace `sched_switch` 文本覆盖时间戳、CPU、PID/TID、任务名、状态和 malformed 行。
- 编码回归覆盖 JSONL 和 Protobuf 中的 `scheduler`、事件数组和丢失计数。
- LiveModel 回归覆盖旧帧缺少 `scheduler`、权限拒绝、事件边界和异常区间拒绝。
- WSL2 验证默认 `off`、tracefs 不可用时的降级以及普通采集回归，不把 WSL2 的内核能力外推到物理 Linux 设备。
- Orin 短测记录 tracefs 挂载、`sched_switch` 可读性、权限和 perf 可用性。当前 Orin 内核没有可用的 `sched_switch` tracefs 事件源，结果应显示不可用，不能用 `/proc/schedstat` 累计计数替代事件流。

## 限制

- 当前 tracefs 后端依赖目标内核开放 `sched_switch` 和 `trace_pipe`。没有 tracefs 或权限不足时只返回诊断状态。
- M14.4 已实现 perf ring 后端。当前 WSL2 和 Orin 因 tracepoint、权限或内核配置限制未打开真实 ring，支持该能力的 Linux 设备仍需补做短时事件流与业务扰动实测。
- 调度事件会增加目标机内核缓冲和采集器读取开销。高频业务设备应先做丢失、CPU 和业务吞吐对照，再开启长期采集。
- 运行区间只反映采集到的内核调度证据，不能单独证明锁等待、I/O 阻塞或业务阶段因果关系。
