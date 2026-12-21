# EmbWave

A Windows desktop monitor for embedded Linux devices with SSH deployment, live system and process metrics, and cross-device dashboards.

面向嵌入式 Linux 开发的桌面监控工具。把设备的网络吞吐量与业务进程的资源曲线放到同一条时间线上，方便查找 ADC 转发或雷达点云传输中的异常。

**V0.1 · M5 进程与历史** 支持同时监控多台 Linux 设备。可按名称、PID、用户和状态查找进程，固定某次运行，回看 CPU、常驻内存和线程数。普通进程保留最近 60 秒，选中、固定或加入仪表盘的进程可积累至 10 分钟。进程退出后有 60 秒可查看末值与历史。同名重启或 PID 复用会产生独立记录。M5 使用两套 WSL2 x86_64 发行版联调，Jetson AGX Orin 硬件验证记录来自 M3。

[M5 进程排查与验证](docs/m5-processes.md) · [M4 多设备监控](docs/m4-fleet.md) · [M3 SSH 连接与 Orin 记录](docs/m3-ssh.md) · [采集器构建与预览](collector/README.md) · [M2 双架构验证](docs/m2-validation.md) · [快照协议](protocol/snapshot.proto)

## 连接 Linux 设备

1. 启动本地试用目录下的 `dist\EmbWave-M5\EmbWave.exe`。首次启动默认展示演示数据，点击左上角 **＋ SSH** 或按 **Ctrl+N**。
2. 输入 IP 或主机名、端口、用户名及密码或私钥，可指定业务网卡、别名和临时目录。核对首次连接显示的主机指纹。
3. 看到 **SSH 实机** 和 **在线** 后，第一帧建立基线，第二帧开始显示 CPU 和网速。可在进程页搜索、固定或添加到仪表盘。
4. 重复添加第二台设备。在左侧设备列表或总览表选中一行，切换该设备的网卡，点击 **指标详情** 查看系统、分核、网络和文件系统。修改顶部采样周期会单独重启该设备的采集会话。
5. 网络中断后按配置重连。使用 **连接记录** 查看当前设备的状态变化。点击 **断开连接** 结束单台采集，或从 **设备** 菜单断开全部 SSH 连接。保存的设备配置不含密码和口令，重开应用需主动连接。

通过 Git 获取源码后需构建桌面端与目标架构采集器。程序会从可执行文件旁的 `collectors/linux-arm64/embwave-collector` 或 `collectors/linux-x86_64/embwave-collector` 加载对应文件。采集器需要支持 M3 的 `--managed` 模式。查看可执行文件路径需使用 M5 采集器，且登录账户有权读取相应的 `/proc/<pid>/exe`。

## 离线演示

![EmbWave M5 进程管理，Qt 演示数据运行截图](docs/m5/processes.png)

[多设备总览](docs/m4/overview.png) · [ADC 联调仪表盘](docs/m1/dashboard.png) · [仪表盘编辑](docs/m1/edit.png) · [浅色主题](docs/m1/light.png) · [V0.1 设计与验收计划](docs/v0.1.md)

### 试用

上方为 M5 离线截图。切换演示与实机模式会重置页面布局。实机会话在演示模式下继续采集，若需停止可使用 **设备 → 断开全部 SSH 连接**。

1. 打开 **ADC 转发联调** 工作区。观察 Orin-01 的发送速率与 Linux-PC 的接收速率。初始曲线在约 20 秒前有一次从约 375 MB/s 降到约 288 MB/s 的波动。对照下方 `adc_forwarder` 的 CPU 峰值，悬停查看具体读数。该场景用于练习时间对照，无法据此判断真实故障原因。
2. 选择 **Orin-01 → 进程**，搜索 `2750`。从启动起约 5 秒时，新的 `adc_test` 会复用旧 PID，再过约 12 秒退出。固定某个进程实例可在筛选列表时继续观察它。退出后的历史保留 60 秒。
3. 在进程页选择运行中的进程，点击 **添加到仪表盘**。编辑图表名称、收发端和进程来源，交换左右两张图后点击 **应用** 或 **取消**。两个工作区独立，布局修改只在当前会话生效。
4. 使用左下角的 **断开** 和 **重连** 模拟采样中断。其他设备继续刷新，缺失时间段在曲线上留空。点击 **暂停显示** 可冻结画面，后台模拟采样继续，恢复显示后回到最新快照。

| 快捷键 | 页面 |
| --- | --- |
| Ctrl+1 | 设备总览 |
| Ctrl+2 | 进程 |
| Ctrl+3 | 仪表盘 |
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

### 生成本地试用目录

按照 [Linux 构建说明](collector/README.md) 分别编译两份采集器，复制到 `build/collectors/linux-arm64/` 和 `build/collectors/linux-x86_64/`。关闭试用版后运行下列脚本。脚本核验 ELF 架构和受控模式，将程序、插件、运行库和两份采集器放入 `dist\EmbWave-M5`，移除测试进程的开发工具搜索路径后尝试启动主窗口。该目录供本地验证，未包含安装程序和完整第三方许可清单。

```powershell
.\packaging\stage-mingw.ps1
```

### 测试与截图

- `demo_source_test` 验证吞吐量异常、进程启动与退出、PID 复用、断线缺测、重连及历史容量。
- `live_model` 和 `session_lifecycle` 验证实机协议、数据模型、主机身份与会话恢复。`ssh_ui_live` 在未提供专用实机测试环境时自动跳过，详见 [实机测试说明](docs/m3-ssh.md)。
- `process_ui` 验证同名实例、筛选排序、固定详情、历史窗口与事件回看。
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
| [desktop/trend.cpp](desktop/trend.cpp) | QPainter 趋势图、游标与缺测处理 |
| [collector](collector) 与 [protocol](protocol) | Linux 原生采样、差分、序列化与快照协议 |
| [tools/preview.py](tools/preview.py) | 标准输入或单次 SSH 预览 |
| [tests](tests) 与 [packaging](packaging) | 自动化验证和 Windows 本地运行目录生成 |

自定义仪表盘的自由布局和持久化安排在 M6。变量 Watch 及高频示波器仍属于后续规划。详细范围见 [V0.1 设计说明书](docs/v0.1.md)。
