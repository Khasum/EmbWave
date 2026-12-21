# EmbWave

A real-time monitoring and visualization tool for embedded devices, featuring automatic connection, system resource tracking, process monitoring, and variable inspection.

面向嵌入式 Linux 开发的桌面监控工具。把设备的网络吞吐量与业务进程的资源曲线放到同一条时间线上，方便查找 ADC 转发或雷达点云传输中的异常。

**V0.1 · M2 采集器** 已在 Jetson AGX Orin 和 x86_64 Ubuntu WSL2 上运行。Linux 端的 `embwave-collector` 通过标准输出提供系统、进程、网卡和文件系统快照。Windows 可通过命令行预览实机数据。**Qt 桌面程序仍为 M1 离线演示**，下方截图使用模拟数据。

[采集器构建与预览](collector/README.md) · [Orin 与 x86_64 验证记录](docs/m2-validation.md) · [快照协议](protocol/snapshot.proto)

## M2 实时预览

已准备好对应架构的采集器后，在 Windows PowerShell 中从项目根目录运行下列命令。将 `user@device` 替换为目标账户和地址。脚本调用本机 OpenSSH，登录后在板端临时目录运行 10 帧并清理，认证信息由 SSH 处理。

```powershell
python tools/preview.py --target user@device --binary dist/EmbWave-M2/linux-arm64/embwave-collector --interface eth0 --process embwave --count 10
```

## M1 桌面端

![EmbWave 设备总览，Qt 实际运行截图](docs/m1/overview.png)

[进程页](docs/m1/processes.png) · [ADC 联调仪表盘](docs/m1/dashboard.png) · [仪表盘编辑](docs/m1/edit.png) · [浅色主题](docs/m1/light.png) · [V0.1 设计与验收计划](docs/v0.1.md)

### 试用

本机已构建时，双击 `dist\EmbWave-M1\EmbWave.exe` 即可。请保留同目录下的运行库、配置和插件子目录。通过 Git 获取源码后，需要先按下文构建。

1. 打开 **ADC 转发联调** 工作区。观察 Orin-01 的发送速率与 Linux-PC 的接收速率。初始曲线在约 20 秒前有一次从约 375 MB/s 降到约 288 MB/s 的波动。对照下方 `adc_forwarder` 的 CPU 峰值，悬停查看具体读数。该场景用于练习时间对照，无法据此判断真实故障原因。
2. 选择 **Orin-01 → 进程**，搜索 `2750`。从启动起约 5 秒时，新的 `adc_test` 会复用旧 PID，再过约 12 秒退出。固定某个进程实例可在筛选列表时继续观察它。退出后的历史保留 60 秒。
3. 在进程页选择运行中的进程，点击 **添加到仪表盘**。编辑图表名称、收发端和进程来源，交换左右两张图后点击 **应用** 或 **取消**。两个工作区独立，布局修改只在当前会话生效。
4. 使用左下角的 **断开** 和 **重连** 模拟采样中断。其他设备继续刷新，缺失时间段在曲线上留空。点击 **暂停显示** 可冻结画面，后台模拟采样继续，恢复显示后回到最新快照。

| 快捷键 | 页面 |
| --- | --- |
| Ctrl+1 | 设备总览 |
| Ctrl+2 | 进程 |
| Ctrl+3 | 仪表盘 |

主题选择会保留到下次启动。演示采样周期为 1 秒，显示最近 60 秒的数据。图表使用十进制 MB/s 表示网络吞吐量，进程常驻内存使用 MiB，进程 CPU 以单核占满为 100%。

## 从源码构建桌面端

桌面端需要 C++20、CMake 3.21 或更高版本和 Qt 6.5 或更高版本的 Core、Widgets 模块。默认启用测试，还需 Qt Test。下列 PowerShell 命令在项目根目录执行，适用于本机的 MSYS2 UCRT64、GCC 15.2、Qt 6.10.1 和 Ninja。

```powershell
$env:Path = "C:\msys64\ucrt64\bin;$env:Path"
cmake -S . -B build -G Ninja -DCMAKE_PREFIX_PATH=C:/msys64/ucrt64 -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
.\build\EmbWave.exe
```

使用其他工具链时，请选择与编译器匹配的 Qt。设计文档中的 MSVC 2022 方案尚未在此版本验证。

### 生成本地试用目录

关闭正在运行的试用版后执行下列命令。脚本面向同一 MSYS2 前缀下的 MinGW、Qt、binutils，收集程序和插件依赖到 `dist\EmbWave-M1`，临时移除开发环境的搜索路径，调用 Windows 图形后端渲染主窗口后退出。输出目录仅供本地验证，未包含正式发布所需的安装程序和第三方许可清单。

```powershell
.\packaging\stage-mingw.ps1
```

### 测试与截图

- `demo_source_test` 验证吞吐量异常、进程启动与退出、PID 复用、断线缺测、重连及历史容量。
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
| [desktop/overview.cpp](desktop/overview.cpp)、[process_page.cpp](desktop/process_page.cpp)、[dashboard_page.cpp](desktop/dashboard_page.cpp) | 三个页面及交互 |
| [desktop/trend.cpp](desktop/trend.cpp) | QPainter 趋势图、游标与缺测处理 |
| [collector](collector) 与 [protocol](protocol) | Linux 原生采样、差分、序列化与快照协议 |
| [tools/preview.py](tools/preview.py) | 标准输入或单次 SSH 预览 |
| [tests](tests) 与 [packaging](packaging) | 自动化验证和 Windows 本地运行目录生成 |

下一步 M3 将在桌面端接入 SSH 认证、按架构选择程序、临时部署、协议握手与会话回收。自定义仪表盘的自由布局和持久化属于后续里程碑。变量 Watch 与高频示波器留待系统监控稳定后评估。详细范围见 [V0.1 设计说明书](docs/v0.1.md)。
