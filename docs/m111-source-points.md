# M11.1　从源码行查看硬件执行断点事件

EmbWave 0.4.0 · 2026-12-28 · Windows x64 → SSH → Jetson AGX Orin / WSL2

**在 Windows 上选中一条指令和一个线程，能看到它什么时候执行、在哪个 CPU 上执行，以及两次记录之间隔了多久。** 本版本用 Perf 硬件执行断点。无需修改现有业务源码、改写指令、重编内核或启用 Uprobe。测试使用自带样例和普通账户，未改系统权限或现有业务进程。

![Windows 端实测，Orin 执行第 18 行的 str 指令，界面显示时间、间隔、TID 和 CPU](m111/orin-point.png)

图中选中 [point_pipeline.cpp 第 18 行](../examples/point_pipeline.cpp#L18)。右侧显示运行 PC、文件偏移和汇编。下方竖线代表已收到的事件，散点表示相邻记录间隔。截图时实收 306 条，最近的平均间隔约 5.07 ms。截图早于卸载，最终计数以设备回执为准。

## 上手与范围

1. 按[使用指南第 4.3 节](user-guide.md#43-从源码行采集一个线程的事件)编译运行样例，用 **Ctrl+4** 进入工作区。先选文件，再映射本地或远端源码。在查找框输入 `:18` 回车。
2. 点菱形或 **设采集点**。优化后有多个候选时，需明确选择指令。空行、冲突的源码、未知指令、不可执行偏移和缺少 Build ID 的目标无法直接启用。缺少构建时源码摘要会在确认框提示。修改本地文件后需重新核对。
3. 选择 **ew-parse**，逐次记录。点击 **开始采集** 后核对进程、线程、指令和抽样规则，取消不会占用断点。改用 **ew-send** 前先 **卸载断点**。两条线程分别在每次调用后休眠约 5 ms 和 20 ms，都会执行同一行。
4. **暂停显示** 仅冻结当前视图。可调窗口为 100 ms 至 10 s，右端为最后一条记录。表格悬停查看设备单调时间。关闭或隐藏面板不会卸载断点。卸载后可查阅历史，重复点同一位置会重新展示面板。换点、移除、重新开始或切换调试目标会清空原记录。
5. **命中位置在指令执行前**。一行代码可能对应多条指令，循环展开或内联也会改变命中语义。该时间间隔不能直接解释为整行代码的耗时。

仅支持主程序、一个线程和一个采集点。当前记录事件元数据，不在业务线程同步读取变量，不传寄存器或原始栈。Watch 周期采样独立工作。不能用时间上最接近的 Watch 数据充当命中瞬间的局部变量。[M11.0 可行性实验](m11-hardware-breakpoints.md)对已知样例验证过寄存器和栈数据，任意业务变量的定位和求值仍需后续开发。

## 路径和协议

| 层次 | 实现与检查 |
| --- | --- |
| [源码视图](../desktop/source_view.cpp) | 复用 DWARF 行表、反汇编和可执行加载段确定唯一的指令及 ELF 文件偏移。选择和实际挂载分开。 |
| [调试工作区](../desktop/debug_page.cpp)和[采集点面板](../desktop/point_panel.cpp) | 通过单独的 SSH 执行通道请求线程目录。按 TID 和线程启动时刻保持选择。挂载期间锁定目标、线程和频率，避免切换错位。 |
| [Linux 采集器](../collector/point.cpp) | 核验 boot ID、PID、进程启动时刻、属主、主程序映像、Build ID、TID 与线程启动时刻。按可执行映射的设备号、inode、文件偏移和 ELF 可执行段还原运行 PC，处理 PIE / ASLR。 |
| Perf | `PERF_TYPE_BREAKPOINT`、`HW_BREAKPOINT_X`、pinned、指定 TID、用户态。记录指令 PC、PID/TID、CLOCK_MONOTONIC 纳秒和 CPU。校验命中身份，读取硬件计数、丢失与限流信息。 |
| [事件历史](../desktop/point_history.cpp) | 验证整批后更新。保留 64 位时间戳、相同时间戳的不同事件和累计计数。界面以约 50 ms 的节拍更新，绘制速率与命中速率独立。 |

同版本桌面端和采集器使用 `--point PID START_TICKS BOOT_ID`。控制端按行发送命令，设备回传 4 字节大端长度和 UTF-8 JSON。时间、地址和累计计数以十进制字符串表示。此通道不使用系统快照的合并刷新策略。

| 操作 | 响应 |
| --- | --- |
| 建连或未挂载时发送 `LIST` | `threads` 提供 Build ID、线程名、TID 和启动时刻。空闲时约每 500 ms 发送 `idle`。 |
| `ARM BUILD_ID TID TID_START_TICKS FILE_OFFSET EVERY_N` | 文件偏移为十进制。N 取 1 至 1,000,000。成功返回 `armed`，包含运行 PC、TID 和 N。 |
| 采集中 | `events` 每批最多 256 条，包含累计 hits、lost、throttle 和若干 [单调时间 ns, CPU]。设备约每 32 ms 检查缓冲区，大批数据可提前唤醒。 |
| `DISARM` | 先禁用断点，再排空并发送 `done`。可以重新选择线程和挂载。 |
| `PING`、`STOP` | 心跳续期。停止或输入流关闭时释放资源并退出。要核对终态，应先等待 DISARM 回执。 |

**如何读计数。** 对最终命中数 H 和周期 N，应记录 ⌊H/N⌋ 条，已过滤为 H − ⌊H/N⌋。卸载后以设备报告的丢失与应收减实收的较大值计算缺失，避免重复计数。运行中只列已知缺失，链路中断时可能无法取得完整终态。例如命中 65 次、N 为 10、实收 6 条，过滤是 59，缺失是 0。速率与最短、平均、最长间隔使用最近最多 512 条实收记录。视图最多保留 16,384 条，滚出视图不会计为缺失。

**异常处理。** 当 Linux 拒绝访问、断点槽位不足、线程退出、同 PID 切换映像或设备能力不足时显示原因。内核限流、设备输出积压或持续阻塞、PC 缓冲区溢出会停止采集。设备未收到心跳约 15 秒后释放。断线保留已接收数据，不自动对新连接挂载。权限和槽位以实际打开事件为准，Watch 的 `--watch-run` 不授予 Perf 权限。

## 实测记录

| 2026-12-28 短测 | Jetson AGX Orin | WSL2 |
| --- | --- | --- |
| 系统与构建 | ARM64，5.10.120-tegra，GCC 9.4 | x86_64，Ubuntu 24.04，GCC 13.3。便携包的采集器用 Ubuntu 20.04 GCC 9.4 构建 |
| 样例第 18 行 | `str x1, [x0]` | `mov %rsi,(%rdi)` |
| Linux CTest，含硬件专项 3 项 | 16/16 | 16/16 |
| T06，受控 ew-parse，逐次记录 | 1,000 次命中，1,000 条 | 1,000 次命中，1,000 条 |
| T06，受控 ew-parse，每 10 次 | 1,000 次命中，100 条 | 1,000 次命中，100 条 |
| 受控 ew-send，每 3 次 | 1,000 次命中，333 条 | 1,000 次命中，333 条 |
| Windows 经 SSH，直接启动样例，ew-parse，逐次 | 332 次命中，332 条 | 338 次命中，338 条 |
| Windows 经 SSH，直接启动样例，ew-send，每 10 次 | 65 次命中，6 条 | 65 次命中，6 条 |

- 受控样例有独立业务计数。执行另一线程的同一行时所选点计数不增加。错误进程、启动时刻、Build ID、偏移、周期、受限目标、退出和同 PID exec 均进入预期路径。STOP、EOF 后能重新挂载。WSL2 Ubuntu 20.04 另通过单点集成测试。WSL2 额外验证了阻塞输出约 2 秒与无心跳约 15 秒后退出。
- Windows Release 本地测试 17/17。另用 Qt 离屏界面驱动实际 SSH 会话，覆盖源码映射、确认和取消、切换线程、暂停和继续、卸载对账、重选同一行保留历史、移除、刷新及断线回看。表中 Windows 数量随运行时间变化。Orin 另通过 `--watch-run` 启动样例的联调。WSL2 直接启动时出现 Watch 读取被拒绝，Perf 可正常工作。原工作区、变量波形及双设备 SSH 回归均通过。
- Windows 便携包通过 122 项文件校验、启动检查和破坏性副本测试，含双架构采集器和两个样例。只在本机验证，未做独立干净 Windows 环境验收。
- **实时性边界。** 硬件断点仍在每次命中时产生异常开销。每 N 次记录能降低数据处理量，无法同比消除触发成本。本轮没有用实际 ADC、雷达高速业务测扰动，未验证长期无丢失或硬实时上限。

## 复测

Linux 在仓库根目录执行以下命令。需要普通测试账户、可用的用户态 Perf 执行断点、C++17、GNU binutils、CMake 和 Python 3。

```bash
cmake -S . -B out -DEMBWAVE_BUILD_DESKTOP=OFF -DCMAKE_BUILD_TYPE=Release -DEMBWAVE_TEST_HW_BREAKPOINTS=ON
cmake --build out --parallel
(cd out && ctest --output-on-failure)
(cd out && ctest -V -R '^point_live$')
```

[Linux 集成测试](../tests/point_live.py)只操作它启动的样例。若设备不支持或拒绝创建断点，需检查实际跳过或失败原因，不能计为通过。

Windows 按 [README](../README.md) 构建后运行 `ctest --test-dir build -LE integration --output-on-failure`。要单独运行 [point_ui_live](../tests/point_ui_live.cpp)，先在测试设备编译并保持样例运行，提供环境变量 `EMBWAVE_A_HOST`、`EMBWAVE_A_PORT`、`EMBWAVE_A_USER`、已核验的 `EMBWAVE_A_FINGERPRINT`、测试私钥路径 `EMBWAVE_FLEET_KEY`、样例的 `EMBWAVE_POINT_PID` 和编译时及远端一致的工程根目录 `EMBWAVE_TEST_SOURCE`。从仓库根目录执行 `build\point_ui_live.exe -platform offscreen`。未指定目标时该测试跳过。勿将账户凭据、测试私钥或主机配置提交到仓库。
