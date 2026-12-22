# 高速业务扰动探针

在 Linux 或 WSL2 的仓库根目录中编译。每次运行只测一种速率，标准输出为一行 JSON。运行失败时返回非零状态，错误写入标准错误。

```sh
mkdir -p build
g++ -std=c++17 -O2 -pthread tests/throughput_probe.cpp -o build/m7-throughput
./build/m7-throughput --mbps 375 --seconds 8 --warmup 2 --per-second
./build/m7-throughput --mbps 200 --seconds 8 --warmup 2 --per-second
```

- `--mbps` 使用十进制 **MB/s**。375 对应 3000 Mbit/s 的 ADC 转发数据量，200 对应雷达点云峰值数据量。
- `--seconds` 指定测量时间，范围 1–600 秒，默认 8 秒。`--warmup` 指定同一连接上预热的时间，范围 0–60 秒，默认 2 秒。
- `--per-second` 可选。结束时附加 `per_second` 数组，按计划发送时间将帧归入各自的 1 秒窗口。`offset_s` 从 0 开始，基准 `start_mono_ns` 来自 Linux 的 `CLOCK_MONOTONIC`。

收发线程仅经 127.0.0.1 的临时 TCP 端口通信，无需 root。每 1 ms 计划发送一帧，固定载荷为 375000 或 200000 字节。若发送线程已迟到至少 1 ms，则跳过该帧，避免补发突发流量。接收端检查帧序号和尾标记，不做全载荷校验。

## 读数

| 字段 | 含义 |
| --- | --- |
| `received_MBps` / `on_time_MBps` | 完整接收 / 在计划发送后 1 ms 内接收的有效载荷速率，均扣除 16 字节帧头尾。汇总分母 `elapsed_s` 包含最后一帧超出测量窗口的时间。 |
| `missing_frames` | 计划帧数减去收到的帧数，等于发送端跳过的 `skipped_frames` 加已发未收的 `transport_missing_frames`。这些是应用层计数，无法推算 TCP 丢包率。 |
| `late_frames` | 收到但延迟达到或超过 1 ms 的帧，计入接收帧数。 |
| `release_*` | 所有帧从计划发送到发送线程实际处理的延迟，含跳过的帧。 |
| `latency_*` / `transfer_*` | 完整帧从计划发送 / 实际开始发送到接收完毕的延迟。 |
| `cpu_pct` / `rss_peak_kib` | 探针收发线程合计 CPU 占用，单核为 100%。内存取汇总前的进程 VmHWM，包含预热和计时数组，无法读取时为 null。 |

延迟后缀 `_p99_us` 和 `_max_us` 分别表示第 99 百分位和最大值，单位为微秒。P99 取升序第 ⌈0.99 × 样本数⌉ 项，无样本时为 null。

建议交替重复无监控基线与各监控配置，固定速率、时长及其他负载，同时比较准时吞吐、漏帧、超期与尾延迟。1 ms 是本探针的模拟节拍。WSL2 回环测试覆盖本机调度、内存拷贝和 TCP 协议栈，实际 CSI、网卡、DMA 和 Orin 上的业务扰动仍需实机测量。
