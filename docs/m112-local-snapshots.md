# M11.2　按源码行同步采集局部变量

EmbWave 0.5.0 · Windows x64 · Jetson AGX Orin ARM64 和 WSL2 x86_64 · 2026-12-28

**选定一条指令和一个线程，每次采集最多得到 8 个同一时刻的参数或局部变量值。** 设备对一条 Perf 命中记录求值，Windows 以该事件的序号联动 Watch、快照示波器和事件表。原有周期 Watch 独立运行，不会把相近时间的读数拼到快照中。

## 试用

按[使用指南 4.4](user-guide.md#44-按源码行同步查看局部变量)启动 [point_locals.cpp](../examples/point_locals.cpp#L28)。在调试工作区选择源文件，映射源码，定位第 28 行 `counter = frame_id;`，选择线程 `ew-parse`。勾选 `frame_id`、`residual` 和 `velocity`，核对确认框后开始。

![Windows 通过 SSH 连接 Orin，在波形选择 B，Watch 和事件列表定位到第 180 条快照](m112/orin-snapshot.png)

上图是 Orin 的实际记录。显示停在第 230 条，B 游标选中第 180 条，右上角 Watch 和右下角事件行同时显示帧号 `9007199254741788`、残差 `-100`、速度 `-25`。两个游标的设备时间差为 283,703.168 μs。暂停期间设备仍在采集。用 **卸载断点** 停止并核对最终计数。

![WSL2 上的三路实时快照，波形分轨，表格和 Watch 跟随最新事件](m112/wsl-live.png)

第二张图来自 WSL2 的实时显示。每条记录的帧号大于 2⁵³。设备用十进制字符串传输数字，Watch 和表格保留整数原值。分轨绘图在大整数附近使用相对基准的差值。多路共轴绘图会受浮点精度和量级差异影响，精确核对应查看原值。

- 在 **采集点 A** 的 Watch 勾选或筛选变量。只显示当前位置能发现的局部变量和参数。不可用的行显示原因。无可用值时，仍可只采集事件。
- 单击事件行或波形自动冻结显示。左键、右键分别定位 A、B。滚轮调整时间窗。在 **事件间隔** 和 **快照示波器** 间切换不改变采集配置。按 **继续显示** 跟随实时数据。
- 事件表保留最近 16,384 条，首行是最新一条。相同时间戳的记录具有不同接收序号。波形横轴分辨率为微秒，重叠命中可从事件表逐条选取。时间差按原始纳秒值计算。
- 如要改选线程或字段，先卸载。勾选状态仅配置下一次启动，历史数据仍按原字段顺序展示。换到新指令会清空历史并重新解析，重新点击相同位置可保留历史。断线不自动重挂。

## 一次命中如何形成一组数值

1. **从行到指令。** 沿用 [M11.1](m111-source-points.md) 的行表、反汇编和指令候选。设备验证进程实例、主程序 Build ID、可执行映射和 ELF 文件偏移。用链接地址查调试信息，用叠加实际映射偏移后的 PC 挂断点。触发发生在该指令执行前。
2. **从指令到变量。** [point_snapshot.cpp](../collector/point_snapshot.cpp) 使用 elfutils libdw 查找编译单元、作用域、变量 DIE 和当前 PC 的位置区间。剥离 typedef、const、volatile 等限定，识别支持的标量。对同源文件未越过声明行的局部变量保守禁用。内层同名变量遮蔽外层变量。缺失或多重位置只显示原因。
3. **解释寄存器和帧。** 支持单一的 `DW_OP_regN/regx`、`DW_OP_fbreg` 和受限的 `DW_OP_bregN/bregx`。按架构映射 DWARF 和 Perf 的寄存器编号。遇到 `DW_OP_call_frame_cfa` 时，从主程序 .eh_frame 或匹配调试文件的 .debug_frame 获取该 PC 的 CFA 规则。只使用能归约为栈指针或帧指针加固定偏移的栈地址。
4. **同次取值。** [point.cpp](../collector/point.cpp) 根据勾选字段确定寄存器掩码。全是通用寄存器时不请求栈。需要栈时，从命中时的 SP 开始最多复制 1,024 字节，按该样本的实际有效长度检查边界。逐项恢复有符号、无符号、布尔、部分枚举和 32/64 位浮点。不会在业务线程继续运行后补读内存。
5. **传输与显示。** 原始栈和寄存器留在设备，不随记录传输。非有限浮点、缺少寄存器、栈副本不够长等情况只把相应字段标为缺测。桌面端[先校验整批事件](../desktop/point_history.cpp)，再更新[局部变量 Watch](../desktop/point_watch.h)和[事件视图](../desktop/point_panel.cpp)。事件丢失、每 N 次过滤和单个字段缺测各有不同含义。

### 通道增量

继续使用 `--point PID START_TICKS BOOT_ID`。启动时获取线程，未挂载时可查询变量。桌面只提交目录编号，不能自定义寄存器、内存地址、长度或表达式。

| 请求 | 结果 |
| --- | --- |
| `LOCALS BUILD_ID FILE_OFFSET` | 返回 `locals`，回显 buildId、十进制 offset 和可选提示 note。fields 最多 256 项，含 id、name、type、kind、bytes、location、reason。reason 非空的项不可选。 |
| `ARM BUILD_ID TID THREAD_TICKS FILE_OFFSET EVERY_N [ID,ID,...]` | 可省略编号列表以保留元数据模式。选择 1～8 个不重复的编号时必须与最近一次查到的位置一致。设备通过 armed.ids 确认顺序。 |
| `events` | 元数据模式仍为 `["时间戳",CPU]`。快照模式追加数组，例如 `["987654321",3,["9007199254741788","-100","-25"]]`。单项缺测为 JSON null。 |
| `DISARM` | 禁用、排空、核对实收和应收。重复挂载、目标退出、同 PID 替换映像、控制超时与输出阻塞沿用单点事件的生命周期管理。 |

### 能力边界

- **设备。** 已有的用户态 Perf 硬件执行断点、通用寄存器采样能力、必要的栈采样能力和调试访问权限。无需修改业务源码、重新编译内核或开启 Uprobe。使用普通账户验证。创建采集点和周期读取内存分别检查权限。
- **调试信息。** 主程序内嵌 DWARF 或通过 [Watch 符号校验](../collector/watch_symbols.cpp)的独立文件。支持现有 Build ID 与 .gnu_debuglink CRC 检查。缺少调试信息不能从源码设点。已知合法偏移的元数据协议仍可单独工作。没有库、没有可用位置时显示诊断。
- **位置和类型。** 仅限能由一个通用寄存器或栈中固定位置表示的标量。暂不支持专用浮点 / SIMD 寄存器、分片或计算表达式、指针追踪、引用解引用、结构体、数组、TLS、共享库及 x86_64 栈指针以下红区。内联、优化、未初始化和指令重排可能影响可用性。可定位不保证变量已由业务逻辑赋值。
- **时序。** 即使 N 大于 1，每次命中仍有断点开销。复制栈、字段转换和传输会增加开销。此处的功能短测未证明在长时间、高速 ADC 转发或雷达负载下能满足实时性要求。样例的 5 ms 和 20 ms 休眠用于区分线程。

## 验证记录

| 场景 | Jetson AGX Orin，GCC 9.4 | WSL2 Ubuntu 24.04，GCC 13.3 |
| --- | --- | --- |
| 优化构建 | ARM64，DWARF 4 | x86_64，DWARF 5 |
| 第 28 行参数和两个局部量 | x2、[sp+24]、[sp+28] | rsi、[rsp+12]、[rsp+16] |
| -O0 DWARF 4 | [sp+16]、[sp+40]、[sp+44] | [rbp-48]、[rbp-20]、[rbp-16] |
| 受控 1,000 次命中，3 项逐次取值 | 1,000 组正确 | 1,000 组正确 |
| 更换线程、调换字段顺序，每 10 次 | 100 组正确 | 100 组正确 |
| 单项每 3 次、双项每 7 次 | 333 组、142 组正确 | 333 组、142 组正确 |
| -O0 与外部符号各 1,000 次 | 2,000 组正确 | 2,000 组正确 |
| 8 项同时采集，第 9 项拒绝 | 1,000 组正确 | 1,000 组正确 |
| Linux CTest，含 5 项硬件测试 | 18/18 | 18/18 |
| Windows 经 SSH，逐次采集 | 422 次命中，422 组 | 412 次命中，412 组 |
| Windows 经 SSH，每 10 次 | 75 次命中，7 组 | 79 次命中，7 组 |

每个平台的两项局部变量专项共核验 **4,575 组**。受控程序独立维护命中次数，按预期帧号、低 8 位减 128 的有符号残差及其四分之一逐项比对。8 项边界测试另含最大无符号和最小有符号 64 位数、8/16 位整数、double、布尔、NaN 和无穷大。非法、重复、超量、未查询、错位置的选择，以及外部文件 CRC 错误都被拒绝。

- WSL2 Ubuntu 20.04 GCC 9.4 也通过两项专项。临时加载完整 elfutils 0.176 运行库及架构模块。移除测试进程的临时库搜索路径后，缺少 libdw 的环境仍可采集 1,000 次命中的 100 条元数据。
- Windows Release 本地测试 17/17。另用 Qt 离屏界面驱动真实 SSH 连接，逐条核验列表数值和步长、Watch 与 A/B 游标、暂停和继续、重新选行、断线回看。原有只采事件、周期调试、变量波形及双设备 SSH 回归通过。截图截自运行中，最终数字取自卸载回执，随运行时长变化。
- Windows 便携包包含两种架构的采集器和 3 个示例。通过启动验证、123 项文件清单检查及 8 项异常包检查。未在另一台干净 Windows 主机验证。

## 构建与复测

从项目根目录执行。Linux 构建环境需要 C++17、GNU binutils、CMake、Python 3 和 elfutils 开发头文件。Ubuntu 可使用 libdw-dev 与 libelf-dev。若使用 SDK，传入 `-DEMBWAVE_DW_INCLUDE_DIR=/path/to/usr/include`。运行时按需加载设备上的 libdw.so.1，便携包不分发该库。

```bash
cmake -S . -B out -DCMAKE_BUILD_TYPE=Release -DEMBWAVE_BUILD_DESKTOP=OFF -DEMBWAVE_TEST_HW_BREAKPOINTS=ON
cmake --build out --parallel
(cd out && ctest -V -R '^point_locals_')
(cd out && ctest --output-on-failure)
```

检查日志中确实运行了 [point_locals_live](../tests/point_locals_live.py) 和 [point_locals_limits](../tests/point_locals_limits.py)。缺头文件时 CMake 不注册这两项，缺运行库或硬件权限可能跳过，均不能算作快照验证通过。

Windows 按 [M11.1 联调说明](m111-source-points.md#复测)提供 SSH 测试环境，将目标换成 `point-locals`，令 `EMBWAVE_POINT_PID` 指向新进程，设置 `EMBWAVE_POINT_LOCALS=1`。运行 [point_ui_live](../tests/point_ui_live.cpp) 的 `-platform offscreen` 模式。去掉该变量并改回 `point-pipeline` 即可回归只采事件的场景。
