# M16 正式发布与兼容性记录

## 目标

M16 解决 x86_64 与 ARM64 collector 的 DWARF 局部变量能力差异，补做 24 小时 WSL2 稳定性、真实 Perf 能力验证，并建立可复现的正式发布门禁。项目版本继续使用 `0.8.1`，发布里程碑为 `M16`，避免改变已有协议版本和桌面端兼容判断。

## 能力一致性

正式包要求两份 Linux collector 均为 64 位 little-endian ELF，版本为 `0.8.1`，并包含运行时加载 `libdw.so.1` 的代码标记。

```powershell
python tools/libdw_parity.py `
  --x86-collector build-wsl-m16-dw/collector/embwave-collector `
  --arm64-collector build/collectors/linux-arm64/embwave-collector

python tools/release_check.py --root . `
  --x86-collector build-wsl-m16-dw/collector/embwave-collector `
  --arm64-collector build/collectors/linux-arm64/embwave-collector `
  --require-libdw
```

本轮 x86_64 collector 使用 Ubuntu 24.04 的 `libdw-dev`、`libelf-dev` 临时解包头文件构建，不修改 WSL2 系统包。两份 collector 均通过 parity 和强制 `libdw` 检查。

## 24 小时 WSL2 门禁

测试脚本为 `tests/collector_24h_soak.py`，按 1 Hz 采样，保留每帧 JSONL、分钟 checkpoint 和最终 summary。只有以下条件全部满足才算通过。

- `summary.status` 为 `completed`
- `elapsed_seconds >= 86400`
- `frames == 86401`
- `skipped_intervals == 0`
- `dropped_snapshots == 0`

当前 M16 运行目录为 `build-wsl-m16-dw/m16-soak-24h-20261229-150000`，已完成并生成最终 `summary.json`。由于 `skipped_intervals=8`，严格门禁仍未通过。

## 真实 Perf 设备门禁

正式 Perf 验收要求设备存在 `sched_switch` tracepoint，collector 报告 `scheduler.supported=true`，至少连续运行 10 分钟，并记录 `events_seen`、`lost_events`、`parse_errors`、CPU、RSS 和采样抖动。

Orin 当前实测为 Linux `5.10.120-tegra`。`perf_event_paranoid=2`，`kptr_restrict=1`，tracefs 目录存在但 `sched_switch/format` 和 `sched_switch/id` 不存在。ARM64 `perf_event_open` 探针的软件计数器和 tracepoint 均返回 `EPERM`。因此 Orin 只通过安全降级验证，真实 Perf 事件流仍未验收。详见 [M16 真实 Perf 设备验证](m16-perf-device.md)。

```sh
python3 tests/m16_perf_capability.py /path/to/embwave-collector
```

脚本输出 `status=blocked` 时必须显示能力受限原因，不能把基础快照输出解释为 Perf 通过。

## 正式发布流程

1. 在干净 Release 构建目录重新配置 `EMBWAVE_MILESTONE=M16`。
2. 生成含 `libdw` 的 x86_64 collector，并从 Orin 或 ARM64 构建机生成含 `libdw` 的 ARM64 collector。
3. 运行 parity、协议、CTest 和 Linux `cmake --install` 检查。
4. 使用 `packaging/stage-mingw.ps1` 生成全新输出目录。该脚本拒绝缺少 `libdw.so.1` 的 collector。
5. 运行 `tests/portable_test.ps1`，再用 `tools/release_check.py --require-libdw --package-dir` 检查包内两份 collector，而不是只检查构建目录。
6. 保存 ZIP、SHA-256、构建工具链、测试 summary 和依赖许可证材料。
7. 升级测试必须在独立目录解压，确认工作区文件不被覆盖，旧 collector 进程被停止，重新连接后架构、版本、能力和进程实例重新核对。

## 当前状态

| 门禁 | 状态 |
| --- | --- |
| x86_64 与 ARM64 `libdw` 能力一致 | 已通过 parity 和 `--require-libdw` 检查 |
| x86_64 collector CTest | 已通过 24/24，包含 Watch 和 M15 组合故障矩阵 |
| WSL2 24 小时长稳 | 已完成 86408.176 秒、86401 帧，`dropped_snapshots=0`，但 `skipped_intervals=8`，严格零跳周期门禁失败 |
| Orin 真实 Perf 事件流 | blocked，已完成阻断诊断和安全降级 |
| M16 Windows 正式包 | 包校验已通过，ZIP SHA-256 为 `f9b5c9dc92d8ebca8f7038019a270c4a033cefea26071c67d3c2947faa216200`，但正式发布仍被 WSL2 零跳周期门禁阻断 |

## 发布阻断条件

任一 collector 缺少 `libdw`、版本或架构不一致、24 小时 summary 未完成、真实 Perf 设备结果被错误标成 verified、包内 collector 与构建目录不一致、许可证清单缺失或升级后仍残留旧 collector 进程时，不得把 M16 标记为正式发布。
