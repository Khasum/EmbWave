# EmbWave

A Windows desktop monitor for embedded Linux devices with SSH deployment, live system and process metrics, cross-device dashboards, and source-triggered snapshots of C/C++ local variables.

面向嵌入式 Linux 开发的桌面监控工具。把设备的网络吞吐量与业务进程的资源曲线放到同一条时间线上，方便查找 ADC 转发或雷达点云传输中的异常。

**V0.8.1 · M16 正式发布与能力一致性**　在帧关联视图中浏览多帧连续时间线，并任意选择两帧、共同零点、阶段耗时和变量快照进行差分。手动录制写入 EWREC1，活动文件按批次 flush，异常结束后可以回看已完成的前缀。条件捕获支持预触发历史、阈值触发、后窗封存、离线条件窗口和设备侧历史段取回。离线比较会同步高亮连续时间线，Watch、点事件和源码位置保持联动。[M13.1 录制与回放](docs/m131-recording.md) · [M13.2 实现与验收](docs/m132-conditional-capture.md)

**M14.1 批量分析与源码溯源**　离线回放新增批量分析入口，支持业务键和端到端范围筛选、缺测/多重命中/逆序/时延离群筛选，以及端到端和各阶段的最小值、最大值、均值、P50、P95、P99。源码位置页支持按 DWARF 路径自动匹配本机源码、显示摘要状态、列出候选冲突，并读取本机 Git HEAD、分支和工作区修改状态。[M14.1 设计与验收](docs/m141-batch-analysis.md)

**M14.2 系统资源与时间域**　调试工作区新增系统资源页，显示 CPU、核心、内存、网络和采集器资源轨道，并标明完整性、设备时间戳或按周期推算的精度。时间域诊断区分设备单调时钟、PC 收包时钟和 RAW 时钟，检查倒退、重复、周期缺口、漂移与整数精度。调度事件没有内核证据时会明确降级，不把业务经过时间解释成线程运行区间。[M14.2 设计与验证](docs/m142-system-tracks.md)

**M14.3 CPU 调度事件**　采集器新增可选的 tracefs `sched_switch` 后端和 `Scheduler` 快照字段，传输线程运行区间、能力状态、解析错误和事件丢失计数。桌面端兼容旧快照并在资源轨道中显示调度证据。没有 tracefs 或权限不足时继续普通采集并明确降级，perf ring 后端已接入，按每个在线 CPU 读取 `sched_switch` ring buffer，并在权限或内核能力不足时明确降级。[M14.3 设计与限制](docs/m143-scheduler-events.md) · [M14.4 Perf ring 验证](docs/m144-perf-scheduler.md) · [M14.5 事件流与扰动验证](docs/m145-perf-validation.md)

**M15 稳定性与发布评审**　覆盖组合故障矩阵、WSL2 长稳、Orin 负载对照、依赖材料、Windows 便携包和升级兼容性检查。所有结果区分真实设备证据、环境受限的降级路径和待补测项。[M15 发布与验证记录](docs/m15-release.md) · [M15 组合故障矩阵](docs/m15-fault-matrix.md) · [M15 长稳与 Orin 负载对照](docs/m15-stability.md)

**M16 正式发布与能力一致性**　x86_64 与 ARM64 collector 均要求包含 DWARF 局部变量能力，新增 24 小时 WSL2 长稳、真实 Perf 能力探针和正式发布门禁。[M16 发布与验证记录](docs/m16-release.md) · [libdw 能力一致性](docs/m16-libdw-parity.md) · [WSL2 24 小时长稳](docs/m16-stability.md) · [真实 Perf 设备验证](docs/m16-perf-device.md)。当前 24 小时运行已完成 86401 帧，但出现 8 次跳周期，严格正式发布门禁仍为阻断。

**M11.5 采集扰动评估**　在 Jetson AGX Orin 和 WSL2 上对照独跑、单点、四点及每点 0、1、4、8 个变量。切换 1、5、10 kHz，查看处理时间、超期、丢失、CPU 和协议流量。[测试结果与复现](docs/m115-point-impact.md) · [离线交互图表](docs/m115/report.html)（下载后打开）

M11.5 的提交记录由 `point_impact_report` 离线测试校验。它会重新生成 78 组条件的报告，避免原始 JSONL、CSV 和交互图表发生静默偏差。

**M13.2 条件捕获核心**　已新增可复用的预触发环形历史、阈值比较、后窗封存、重复冷却和异常中断状态机。离线回放可以按局部变量查找条件窗口并定位触发时间，实时 PointPanel 会优先使用支持能力的 Linux 采集器做设备侧缓存，旧采集器自动走 PointJson 兼容路径。两条路径都写入 EWREC `ConditionJson` 并通过规则回执和会话校验，断线后的历史 session 已支持显式发现、选择和分页取回，自动选择仍保持关闭。[实现与边界](docs/m132-conditional-capture.md)

**M11.4 同帧跨点关联**　在接收、解析、算法和发送位置选择同一业务键，按设备时间查看各阶段耗时和端到端延迟。点击阶段可定位源码、历史 Watch 和波形，缺测、重复命中和顺序异常会单独标记。支持不同字段名和第二个键。[三线程试用步骤](docs/user-guide.md#46-按帧号查看跨线程阶段耗时) · [实际截图与验证结果](docs/m114-frame-correlation.md)

![Windows 上位机通过 SSH 显示 Orin 三线程四点的单帧时序，选中 C 查看历史快照](docs/m114/orin-frame.png)

**M11.3 多采集点**　在同一进程选多个源码位置，也可以把同一指令复制到不同线程。每点独立设置快照变量和抽样间隔。启动前检测各线程可用的硬件执行断点，运行中可单独卸载或暂停回看。已在 Orin 和 WSL2 上用两个线程、两处指令同时验证四个采集点。[试用步骤](docs/user-guide.md#45-在两个线程同时采集四个点) · [槽位管理与实测](docs/m113-multipoint.md)

![Windows 上位机经 SSH 显示 Orin 四个采集点，选中 B 查看本次命中的变量和波形](docs/m113/orin-multi.png)

**M11.2 局部变量同步快照**　在调试工作区选择源码行、指令和线程，勾选最多 8 个局部变量或函数参数。设备用 Perf 硬件执行断点采集同一次命中的值。点击事件行或拖动示波器游标，Watch 会显示这一组读数。支持 64 位整数精确显示、独立调试文件和缺测标记。[试用步骤](docs/user-guide.md#44-按源码行同步查看局部变量) · [双平台实测与限制](docs/m112-local-snapshots.md)

![Windows 上位机显示 Orin 三个变量的同步快照，选中事件与波形游标联动](docs/m112/orin-snapshot.png)

**M11.1 源码行采集点**　不勾选变量时只记录事件。可查看指令命中时间、间隔、CPU 和缺失，支持每 N 次抽样、暂停显示和卸载后回看。无需修改已有业务源码或启用 Uprobe。每次命中会影响执行时序。[单点实测](docs/m111-source-points.md) · [M11.0 硬件评估](docs/m11-hardware-breakpoints.md)

![Windows 调试工作区通过 SSH 显示 Orin 上指定线程的硬件断点事件](docs/m111/orin-point.png)

**M10 调试工作区**　在进程管理页选择获准调试的 C/C++ 进程，打开 **调试工作区**。可映射本地或远端源码、核对汇编、订阅最多 8 路变量、暂停回看和测量时间差。默认 100 Hz，可切换 1 kHz，5/10 kHz 为实验档。无需修改业务源码，须具备匹配调试信息和读取权限。[试用与实测](docs/m10-workspace.md) · [性能与扰动](docs/m10-performance.md) · [M9 变量波形](docs/m9-watch.md)

![Windows 通过 SSH 读取 Orin 的示例程序，工作区显示源码、Watch 和三路波形](docs/m10/orin-workspace.png)

[使用指南](docs/user-guide.md) · [兼容性与限制](docs/compatibility.md) · [M8 构建及验收记录](docs/m8-release.md) · [第三方依赖](docs/m8-dependencies.md) · [项目许可证 MIT](LICENSE)

**后续规划**　[调试工作区设计与开发计划](docs/debug-workspace.md) 收录了界面效果图、采集与源码映射方案及分阶段验收场景。M16 已加入 libdw 能力一致性门禁和正式发布验证。M15 已加入组合故障矩阵、发布契约检查和稳定性验证记录。M14.5 已加入 Perf ring 合成记录单测、跨 CPU 稳定排序和失败路径扰动报告。M14.4 已接入可选 perf ring buffer 调度事件后端，支持每 CPU 读取、`PERF_RECORD_LOST` 统计、`CLOCK_MONOTONIC` 和权限降级。M14.3 已接入可选 tracefs 调度事件传输、丢失统计和桌面解码。M14.2 已接入系统资源轨道、时间域诊断和调度能力降级提示。M14.1 已接入多帧批量统计、异常筛选、回放定位、源码自动匹配和 Git 版本状态。M13.1 已接入菜单式手动录制、三条实时数据链路、EWREC 增量写入与活动文件恢复、原始录制查看、基础解码验证、Watch 离线波形、变量显示筛选、A/B 游标、窗口缩放、视窗锁定、区间统计和 P95/P99、按设备时间播放暂停、采集点事件时间联动、frame-config 封存、源码位置元数据、源码行只读预览、连续时间线和离线双帧联动。

[M7.1 真实 24 小时复测](docs/m71-24h.md) · [M7.1 诊断、内存对照与复测](docs/m71-diagnostics.md) · [M7 性能报告、故障覆盖与复测](docs/m7-performance.md) · [高速 TCP 测试方法](tests/throughput_probe.md)

[M6 仪表盘指南与验证](docs/m6-dashboards.md) · [M5 进程排查与验证](docs/m5-processes.md) · [M4 多设备监控](docs/m4-fleet.md) · [M3 SSH 连接与 Orin 记录](docs/m3-ssh.md) · [采集器构建与预览](collector/README.md) · [M2 双架构验证](docs/m2-validation.md) · [快照协议](protocol/snapshot.proto)

## 连接 Linux 设备

1. 启动构建目录下的 `build\EmbWave.exe`，或使用与源码版本匹配的便携包。首次启动默认展示演示数据，点击左上角 **＋ SSH** 或按 **Ctrl+N**。
2. 输入 IP 或主机名、端口、用户名及密码或私钥，可指定业务网卡、别名和临时目录。核对首次连接显示的主机指纹。
3. 看到 **SSH 实机** 和 **在线** 后，第一帧建立基线，第二帧开始显示 CPU 和网速。可在进程页搜索、固定或添加到仪表盘。
4. 重复添加第二台设备。在左侧设备列表或总览表选中一行，切换该设备的网卡，点击 **指标详情** 查看系统、分核、网络和文件系统。修改顶部采样周期会单独重启该设备的采集会话。
5. 网络中断后按配置重连。使用 **连接记录** 查看当前设备的状态变化。点击 **断开连接** 结束单台采集，或从 **设备** 菜单断开全部 SSH 连接。保存的设备配置不含密码和口令，重开应用需主动连接。

通过 Git 获取源码后需构建桌面端与目标架构的同版采集器。上位机按 Linux 架构选择可执行文件旁的 `collectors/linux-arm64/embwave-collector` 或 `collectors/linux-x86_64/embwave-collector`。M16 使用版本 0.8.1，系统快照、周期波形和采集点事件分别走独立通道。请勿混用旧版二进制。构建带快照功能的 Linux 采集器需要 elfutils 与 libelf 开发头文件。运行时按需加载设备的 `libdw.so.1`，缺失时仍可采集不带变量的事件。详见[采集器构建说明](collector/README.md)。

## 离线演示

![EmbWave M6 自定义仪表盘，Qt 演示数据运行截图](docs/m6/edit.png)

[多设备总览](docs/m4/overview.png) · [进程管理](docs/m5/processes.png) · [ADC 联调仪表盘](docs/m6/dashboard.png) · [浅色主题](docs/m6/light.png) · [V0.1 设计与验收计划](docs/v0.1.md)

### 试用

上方为 M6 离线截图。演示与实机分别保存工作区，切换时各自恢复。实机会话在演示模式下继续采集，若需停止可使用 **设备 → 断开全部 SSH 连接**。

1. 打开 **ADC 转发联调** 工作区。观察 Orin-01 的发送速率与 Linux-PC 的接收速率。初始曲线在约 20 秒前有一次从约 375 MB/s 降到约 288 MB/s 的波动。对照下方 `adc_forwarder` 的 CPU 峰值，悬停查看具体读数。该场景用于练习时间对照，无法据此判断真实故障原因。
2. 选择 **Orin-01 → 进程**，搜索 `2750`。从启动起约 5 秒时，新的 `adc_test` 会复用旧 PID，再过约 12 秒退出。固定某个进程实例可在筛选列表时继续观察它。退出后的历史保留 60 秒。
3. 按 **Ctrl+3 → ＋ 新建**，输入工作区名。从左侧指标库把 Orin-01 的 eth0 TX 拖到空白处，再把 Linux-PC 的 eth0 RX 拖到同一张图。拖动标题移动，拖动右下角缩放。在右侧设置图表标题、曲线颜色与范围，点击 **保存布局** 或按 **Ctrl+S**。
4. 在进程页选择运行中的实例，点击 **添加到仪表盘** 或旁边的下拉按钮，选择工作区和指标。手动绑定的进程在 PID 复用时保留原身份，需要重新指定来源。普通进程保留最近 60 秒，选中、固定或加入仪表盘的进程可积累至 10 分钟，退出后可回看 60 秒。
5. 使用左下角的 **断开** 和 **重连** 模拟采样中断。其他设备继续刷新，缺失时间段在曲线上留空。点击 **暂停显示** 可冻结画面，后台模拟采样继续，恢复显示后回到最新快照。

| 快捷键 | 页面 |
| --- | --- |
| Ctrl+1 | 设备总览 |
| Ctrl+2 | 进程 |
| Ctrl+3 | 仪表盘 |
| Ctrl+4 | 调试工作区 |
| Ctrl+PgUp / Ctrl+PgDown | 上一台 / 下一台设备 |

主题选择会保留到下次启动。演示采样周期为 1 秒，默认显示最近 60 秒的数据。进程详情可切换到最近 10 分钟。图表使用十进制 MB/s 表示网络吞吐量，进程常驻内存使用 MiB，进程 CPU 以单核占满为 100%。

## 从源码构建桌面端

桌面端需要 C++20、CMake 3.21+、Qt 6.5+ 的 Core、Widgets、Network 模块，以及 libssh2 开发包和 pkg-config。默认测试还需 Qt Test。CMake 优先使用已有的 Protobuf 与 protoc，缺失时会下载并校验固定版本的源包。下列 PowerShell 命令在项目根目录执行，已验证 MSYS2 UCRT64、GCC 15.2、Qt 6.10.1、libssh2 1.11.1 和 Ninja。

```powershell
$env:Path = "C:\msys64\ucrt64\bin;$env:Path"
cmake -S . -B build -G Ninja -DCMAKE_PREFIX_PATH=C:/msys64/ucrt64 -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
.\build\EmbWave.exe
```

使用其他工具链时，请选择与编译器匹配的 Qt。设计文档中的 MSVC 2022 方案尚未在此版本验证。

### 生成 Windows 便携包

使用本版源码，按 [M8 构建环境说明](docs/m8-release.md) 用 MSYS2 UCRT64、Ninja、固定版本的 Protobuf Lite 与两份 Linux ELF 构建。脚本将收集实际 DLL 的许可材料，生成独立目录、ZIP 和同名 `.sha256` 文件。默认输出到 `dist`，重打包时可指定新的 `-OutputDir`，不会覆盖现有交付物。

```powershell
.\packaging\stage-mingw.ps1
$zip = Get-ChildItem .\dist\EmbWave-*-Windows-x64.zip | Select-Object -First 1
.\tests\portable_test.ps1 -Zip $zip.FullName
```

解压完整目录后按 **F1** 查看使用指南，**帮助 → 第三方组件** 可查依赖和许可材料。解压目录内的 `verify-portable.ps1` 会检查文件清单、完整性和离线启动。另有[可选的 Windows 沙盒验收方法](docs/m8-sandbox.md)。源代码采用 [MIT 许可证](LICENSE)，依赖保留各自的许可。

### 测试与截图

- `demo_source_test` 验证吞吐量异常、进程启动与退出、PID 复用、断线缺测、重连及历史容量。
- `live_model` 和 `session_lifecycle` 验证实机协议、数据模型、主机身份与会话恢复。`ssh_ui_live` 在未提供专用实机测试环境时自动跳过，详见 [实机测试说明](docs/m3-ssh.md)。
- `process_ui` 验证同名实例、筛选排序、固定详情、历史窗口与事件回看。
- `dashboard_model` 和 `dashboard_ui` 验证单位换算与时间对齐、拖放与缩放、数据源重绑、布局保存和异常文件处理。[M6 联调记录](docs/m6-dashboards.md) 包含 WSL2 双目标复测步骤。
- `ssh_fleet_live` 使用两个回环 SSH 端口测试多机隔离、网卡切换、单台重连、变更周期与移除设备。默认跳过，显式启用方式见 [M4 双目标测试](docs/m4-fleet.md)。另可启用 [M5 WSL2 进程生命周期测试](docs/m5-processes.md#复测)。
- `ui_smoke` 使用 Qt 离屏插件，验证页面切换、搜索与固定、编辑应用与取消、切换主题、跨页添加进程和模拟断线。设置下列变量后运行测试即可在构建目录生成截图。

```powershell
$env:EMBWAVE_TEST_SCREENSHOTS = (Resolve-Path -LiteralPath build).Path
ctest --test-dir build -R ui_smoke --output-on-failure
```

## 代码入口与后续里程碑

| 路径 | 内容 |
| --- | --- |
| [desktop/monitor.h](desktop/monitor.h) 与 [monitor.cpp](desktop/monitor.cpp) | 设备和进程快照、模拟数据源、历史采样 |
| [desktop/window.cpp](desktop/window.cpp) | 主窗口、主题、路由和定时刷新 |
| [desktop/ssh_transport.cpp](desktop/ssh_transport.cpp) 与 [session.cpp](desktop/session.cpp) | SSH 认证、SFTP、部署、心跳和断线重连 |
| [desktop/live_model.cpp](desktop/live_model.cpp) | Protobuf 校验、实机快照、缺测处理与进程实例历史 |
| [desktop/overview.cpp](desktop/overview.cpp)、[process_page.cpp](desktop/process_page.cpp)、[dashboard_page.cpp](desktop/dashboard_page.cpp) | 三个页面及交互 |
| [位置解析](collector/point_snapshot.cpp)、[同次采样](collector/point.cpp)、[命中 Watch](desktop/point_watch.h)、[事件面板](desktop/point_panel.cpp) | 局部变量与参数、Perf 硬件断点、事件回看和快照示波器 |
| [变量目录](collector/watch_catalog.cpp)、[读数](collector/watch.cpp)、[窗口](desktop/watch_dialog.cpp)、[波形](desktop/watch_chart.cpp) | ELF/DWARF、进程实例校验、动态订阅与绘制 |
| [desktop/trend.cpp](desktop/trend.cpp) | QPainter 趋势图、游标与缺测处理 |
| [dashboard_model.cpp](desktop/dashboard_model.cpp)、[dashboard_canvas.cpp](desktop/dashboard_canvas.cpp)、[dashboard_editor.cpp](desktop/dashboard_editor.cpp) | 指标与布局模型、版本化 JSON、网格画布、指标树和属性面板 |
| [collector](collector) 与 [protocol](protocol) | Linux 原生采样、差分、序列化与快照协议 |
| [tools/preview.py](tools/preview.py) | 标准输入或单次 SSH 预览 |
| [tests](tests) 与 [packaging](packaging) | 自动化验证和 Windows 本地运行目录生成 |

M7 将加速回放、双目标持续运行和业务负载测量分开记录。WSL2 结果不能推算真实板卡的 CSI、DMA 或物理网卡扰动。M10 增加了双平台的 8 路采样和 TCP 回环短测，具体限制见[性能报告](docs/m10-performance.md)。原始范围见 [V0.1 设计说明书](docs/v0.1.md)。
