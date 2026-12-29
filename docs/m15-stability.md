# M15 WSL2 长稳与 Orin 高速负载对照

## 验证范围

本记录覆盖采集器长时间运行、Orin ARM64 的高速 TCP 回环负载，以及高速负载与采集器同时运行的短时对照。结果区分了可以在当前环境复现的采集器和回环路径，以及仍需真实 CSI、DMA 或物理网络业务补测的部分。

## WSL2 长稳短测

环境使用 WSL2 Linux 6.6.87.2、x86_64 和 `build-wsl-m145/collector/embwave-collector`。测试由现有 `tests/collector_cost.py` 驱动，`process_load.py` 同时维持有界进程负载。

```sh
python3 tests/collector_cost.py --count 120 build-wsl-m145/collector/embwave-collector
```

这次运行持续约 120 秒并接收 120 帧。采集器没有跳周期或丢弃快照。

| 指标 | 结果 |
| --- | ---: |
| 采样帧数 | 120 |
| 可见进程数均值 | 464.83 |
| `sample_us` 均值 | 6,496.6 |
| 采集器 CPU 均值，单核为 100% | 0.6419% |
| RSS 峰值 | 4,718,592 B |
| `skipped_intervals` | 0 |
| `dropped_snapshots` | 0 |

这是一轮 120 秒短稳，不能替代 24 小时长稳。它覆盖了进程创建、退出和持续采样，但没有覆盖 Windows GUI、SSH 重连或真实业务报文。

## Orin ARM64 高速回环基线

Orin 为 Linux 5.10.120-tegra、AArch64。`tests/throughput_probe.cpp` 在 Orin 原生编译为 ARM64 ELF。探针使用本机 loopback TCP，每 1 ms 计划一个固定大小帧。

| 目标速率 | 实收 | 丢失/跳过/迟到 | CPU | RSS 峰值 | 延迟 P99 |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 200 MB/s，3 秒 | 200.000 MB/s | 0 / 0 / 0 | 20.4998% | 2,984 KiB | 225.536 us |
| 375 MB/s，3 秒 | 375.000 MB/s | 0 / 0 / 0 | 32.5388% | 3,340 KiB | 592.960 us |

## Orin 高速负载与采集器并行短测

375 MB/s 探针与当前采集器同时运行。采集器采用 `--system-only`、`--scheduler off`、500 ms 周期，共输出 10 帧。

- 探针实收 375.000 MB/s
- `missing_frames`、`skipped_frames` 和 `late_frames` 均为 0
- 探针 CPU 为 32.5508%，RSS 峰值为 3,212 KiB
- 采集器输出 10 帧，`sample_us` 约为 1,124 至 3,434
- 采集器 RSS 约为 1,421,312 B

## 解释边界

Orin 这组探针是 loopback TCP。它覆盖 ARM64 上的内存复制、TCP 栈和本机调度，不能证明 CSI ADC、DMA、物理网卡、驱动中断或业务队列在 3000 Mbit/s 与 200 MB/s 下没有扰动。

当前 Orin 内核仍无法提供 `sched_switch` tracepoint，Perf ring 真实事件流没有在这轮打开。采集器并行短测也没有调度事件证据。后续需要在具备 tracepoint 和 `perf_event_open` 权限的设备上，使用真实业务源、帧序号、时间戳、队列水位和硬件溢出计数重复对照。
