# M16 WSL2 24 小时稳定性验证

## 目的

M16 使用独立的 `tests/collector_24h_soak.py` 执行 1 Hz 采样，保留每帧 JSONL、分钟级 checkpoint 和最终 summary。测试进程收到 `SIGINT` 或 `SIGTERM` 时会停止采集并将状态写为 `interrupted`，中断结果不能当作通过。

## 复现

在 WSL2 中执行，默认持续 24 小时。

```sh
python3 tests/collector_24h_soak.py \
  build-wsl-m16-dw/collector/embwave-collector \
  --duration-seconds 86400 \
  --interval-ms 1000 \
  --output-dir build-wsl-m16-dw/m16-soak-24h-YYYYMMDD-HHMMSS
```

查看运行状态。

```sh
cat build-wsl-m16-dw/m16-soak-24h-*/checkpoint.json
tail -f build-wsl-m16-dw/m16-soak-24h-*/run.log
```

只有 `summary.json` 中 `status` 为 `completed`、`elapsed_seconds` 不小于 86400、`frames` 为 86401、`skipped_intervals` 和 `dropped_snapshots` 都为 0，才计入 M16 24 小时验收。

可以使用门禁脚本复核最终结果。

```sh
python3 tools/m16_soak_gate.py build-wsl-m16-dw/m16-soak-24h-20261229-150000/summary.json
```

## 当前状态

3 秒 smoke run 已通过，收到 4 帧且 `skipped_intervals`、`dropped_snapshots` 均为 0。此前两次 24 小时 WSL2 运行分别在约 135 秒和 92 秒时收到环境注入的 `SIGTERM`，summary 状态为 `interrupted`，没有计入验收。本轮使用含 `libdw` 的 collector 运行了完整 24 小时，最终结果如下。

| 字段 | 结果 |
| --- | ---: |
| `status` | `completed` |
| `elapsed_seconds` | `86408.176` |
| `frames` | `86401` |
| `skipped_intervals` | `8` |
| `dropped_snapshots` | `0` |
| `sample_us_mean` | `5717.35` |
| `cpu_pct_mean` | `0.56579` |
| `rss_bytes_peak` | `4521984` |

时长、帧数和丢快照条件通过，但零跳周期条件失败。`tools/m16_soak_gate.py` 因此返回 `blocked`，本轮不能计入 M16 24 小时正式验收。

在可保持 WSL2 进程运行的本机终端中重新执行复现命令，完成后只接受 `summary.json` 的 `status=completed`、`elapsed_seconds >= 86400`、`frames=86401` 且跳周期和丢快照均为 0 的结果。

## 解释边界

该测试覆盖采集器进程、procfs 读取、JSONL 输出和有界进程负载。它不替代 SSH 重连、Windows GUI、真实 CSI/DMA 流量或具备 `perf_event_open` 权限设备上的 Perf 调度事件验证。
