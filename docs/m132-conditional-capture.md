# M13.2 条件与异常捕获核心

本次增量先实现设备无关的条件捕获状态机。它位于 `desktop/capture_window.h` 和 `desktop/capture_window.cpp`，不依赖 DWARF、Perf、SSH 或 EWREC 载荷格式。实时入口和离线工作区可以复用同一套窗口语义，避免在高频命中路径中重复实现边界判断。

## 已交付能力

- 有界预触发历史。历史按设备单调时间保存，达到容量后淘汰最早记录。窗口不会用零值补齐不足的前窗。
- 条件比较。支持高于、低于、上穿、下穿和等于。上穿与下穿要求存在有效的前一个值。
- 后触发窗口。触发记录会和前窗一起进入活动段，收到达到后窗截止时间的记录后封存。
- 单次和重复模式。单次完成后进入 `Completed`。重复模式完成后回到等待状态，并按触发时间执行冷却。
- 冲突计数。后窗内再次满足条件的记录保留在当前段，同时增加冲突计数，不复制窗口，也不延长后窗。
- 不完整反馈。前窗不足、设备时间倒退、用户停止、设备退出和传输中断都保留为状态或原因，不伪造完整捕获。
- 缺值语义。非有限条件值被视为未知，不触发比较。未知值仍可保留在窗口中并计数。
- 离线条件窗口。回放窗口可以从已解码的采集点和局部变量中选择条件，查看封存段并定位回放时间。
- PointJson 适配器。已提供按 tag 和字段索引消费已到达事件批次的适配器，批次格式校验在状态机前完成，非匹配点位直接忽略。
- EWREC 条件段。新增 `ConditionJson` 块类型，封存规则、触发时间、窗口完整性、缺值、原因和样本。回放解码器会校验版本、时间、数值和样本边界。
- 显式写盘桥接。`ConditionalPointRecorder` 将适配器封存段送入有界 `RecordingController`，写盘失败会返回错误。它不会自动改变手动全量录制。
- 实时规则编辑。PointPanel 在已有点事件运行时提供条件录制对话框，可以选择采集点、局部变量、比较方式、阈值、前后窗、重复和冷却。支持设备缓存的采集器在设备旁路执行条件判断，旧采集器才在事件到达桌面端后执行兼容逻辑。两条路径都不改变硬件断点命中方式，写入桥会核对事件所属会话，设备切换时不会把旧设备的事件送入新录制。
- 设备侧缓存核心。Linux 采集器新增无 Qt 的 `ConditionCapture` 状态机、`CONDITION` 和 `CONDITION-OFF` 控制命令。它在已选变量的 Point 采样旁路维护有限历史并输出与 `ConditionJson` 同结构的 `condition-segment` 帧。PointPanel 读取 `armed.conditionDevice` 能力，优先发送设备规则并严格核对 `condition-armed` 回执。旧采集器继续使用桌面端适配器，设备侧条件缓存异常会输出 `condition-failed`，清除旁路并继续传输普通点事件。
- 设备侧 spool 与取回协议。采集器用单写线程和 64 条、8 MiB 双上限队列，将已封存的 `condition-segment` 在后台写入带身份头和 CRC 的有界文件。`CONDITION-SPOOL LIST/GET/CLEAR` 提供同一采集器生命周期内的分页查询，PointPanel 公开对应请求 API，并在 GET 返回后校验序号、长度、内层 JSON 和触发时间，再复用现有 EWREC 写盘回调。磁盘重写和 `fdatasync` 不在硬件断点命中线程中执行。
- 跨 collector 重启的显式恢复。采集器新增 `CONDITION-SPOOL DISCOVER` 和 `CONDITION-SPOOL GET-SESSION <nonce> [AFTER LIMIT MAX_BYTES]`。发现只返回与当前 PID、启动 tick、Boot ID 和 Build ID 相符的会话目录，历史读取会重新打开目标文件并执行完整身份和 CRC 校验。历史读取要求当前没有活动采集点，避免同步文件读取暂停 Perf ring 排空。PointPanel 的“发现历史段”入口让用户选择完整 session nonce，取回结果通过独立的历史回调写入当前活动 EWREC，并再次校验录制设备、录制状态和 `ConditionJson`。

## 状态和边界

| 状态 | 含义 |
| --- | --- |
| `Idle` | 尚未布防或已经复位 |
| `Warming` | 预触发历史尚未覆盖请求的前窗 |
| `Waiting` | 具备触发条件，等待有效比较结果 |
| `PostTrigger` | 已锁定触发点，正在收集后窗 |
| `Completed` | 单次窗口已经封存 |
| `Aborted` | 发生退出、取消或时间顺序异常 |

每个封存段保存触发时间、实际起止时间、请求的前后窗、样本、前窗是否完整、后窗是否完整、缺值数量、是否中断以及原因。相同设备时间的记录可以按输入顺序保留。小于最近已接收时间的记录会结束活动段并报告时间倒退。

## 运行时影响

状态机只做有界队列操作、一次条件比较和少量整数时间计算。它不解析 DWARF，不格式化变量，不写磁盘，也不通过 SSH 发送数据。触发前需要持续维护环形历史，因此内存开销与历史容量和单条记录大小近似线性。命中后窗口保存的是已有历史和后窗记录，重复触发不会复制正在收集的后窗。封存段进入独立的有界 spool 队列后由后台线程落盘，队列溢出会在 spool 状态中累计 dropped，不能把后台 `fdatasync` 视为零成本。 LIST/GET/CLEAR 回执还带有入队、落盘、队列拒绝、写盘失败和当前积压计数。后台仍有积压时，控制命令会快速返回“请稍后重试”，不会等待 `fdatasync` 阻塞 Perf ring 排空。

它不能消除硬件断点或跨进程读取本身的扰动。M11.5 的命中频率、点数和变量数量对业务的影响仍应作为设备侧采集预算。条件判断只减少进入后续录制和传输的数据量，不能减少每次硬件命中的触发成本。

## 当前接入边界

离线回放已经接入条件窗口对话框，规则可以作用于封存的已校验 PointHistory。实时调试工作区在采集器声明 `conditionDevice` 时优先布防设备侧条件缓存，回执核对成功后才接收 `condition-segment` 并写入当前 EWREC。旧采集器仍走桌面端事件适配器。设备侧 spool 已支持同一采集器生命周期内的查询和清空，PointPanel 提供请求 API，已在调试工作区提供“取回设备段”入口，按钮按当前序号分页 GET 并复用现有 EWREC 条件段写入回调。桌面端会对最近 1024 个已写入本地录制的条件段保留 SHA-256 指纹，取回和实时事件到达时都跳过同一段，避免正常在线期间的实时帧和 spool 历史重复写入。采集器核心还提供按 PID、启动 tick、Boot ID 和 Build ID 过滤的只读 spool discovery，发现结果必须再次以完整 session nonce 打开并校验 CRC。它只在点通道处于活动状态时启用，取回动作在桌面端控制通道执行，不进入硬件断点命中路径。当前已完成 discovery 控制协议和桌面端显式历史取回。监控 Session 恢复在线后，只要原进程的 PID、启动 tick、Boot ID 和旧 Build ID 都匹配，DebugPage 会自动重建只读调试通道，但不会自动重新挂载采集点或 Watch 订阅。用户随后重新打开点通道时，PointPanel 只自动发送一次“发现历史段”请求，仍要求用户选择完整 session nonce 后才取回，并要求当前录制处于有效状态。用户选定 session 后，桌面端会在 Ready 状态连续分页取回剩余段，限制页数并检查序号前进，进入活动采集或写盘失败时立即停止。历史段不会自动套用当前条件规则，避免把不同 collector 实例或不同规则版本混入同一录制。后续接入时应保留规则版本、触发点、丢失计数和封存原因。设备侧 64 位整数条件目前转换为 double，超过 2^53 的阈值应谨慎使用。

## 验证

Windows Release 非集成 CTest 通过 33/33，其中新增 `capture_window`、`conditional_point` 和 `conditional_recorder` 覆盖完整前后窗、前窗不足、重复与冷却、后窗冲突、异常中断、缺值、倒序时间、PointJson 批次校验、非匹配点位过滤、ConditionJson 编解码和有界录制写盘。回放 UI 验证条件窗口对话框和结果定位，实时 PointPanel 路径已完成编译回归，`replay_decode` 验证条件段回放校验。WSL2 采集器构建及回归通过 22/22，新增 spool 核心和协议回归覆盖权限、完整性校验、分页和同一采集器生命周期内的 LIST/GET/CLEAR。Windows 本轮重新构建 EmbWave，并通过 PointPanel 相关的 4 个测试和 1 个条件测试，`debug_ui_live` 因现有环境条件跳过。WSL2 本轮只验证采集器，没有 Linux Qt 桌面构建。Orin 本轮未取得新的连接证据，不能把本次状态机测试解释成 ARM64 实机验证。

本轮新增取回去重单测和 spool 落盘基准。Windows Release 非集成 CTest 通过 36/36，WSL2 采集器全量 CTest 通过 21/21，包含 `collector_spool_store_benchmark` 和协议计数校验。跨重启恢复增量中，Windows 非集成 CTest 再次通过 36/36，WSL2 `collector_spool_store`、`collector_spool_store_benchmark`、`collector_spool_protocol` 和 `collector_spool_protocol_restart` 通过 4/4。协议回归覆盖 DISCOVER、空历史页、非空旧 session 的 GET-SESSION、载荷 CRC 读取和非法 session nonce，Windows 桌面回归覆盖条件点、录制、去重、debug recovery identity、UI smoke 以及 `point_spool_recovery` 历史 spool 发现与自动分页，共 6/6。WSL2 这次实际短测使用 256 字节载荷，8、32、128 条记录的 `append` P50 分别约为 1.55、1.70、1.90 ms，P99 分别约为 1.63、2.35、3.64 ms。该数据只反映当前 WSL2 文件系统和一次运行，不能作为 Orin 闪存性能结论。

硬件测试配置新增 `collector_spool_protocol_live`，会启动 `point-pipeline`，真实执行 `GROUP`、`CONDITION` 和非空 `LIST/GET`，并核对入队、落盘及丢弃计数。当前 WSL2 因缺少 elfutils/libdw，实测安全跳过，未把跳过结果计为通过。Orin 若具备 libdw、Perf 执行断点权限和对应槽位，可直接运行该测试。

从仓库根目录复现 Windows 核心测试可以使用以下命令。

```powershell
cmake --build build --config Release --target capture_window_test
ctest --test-dir build -C Release --output-on-failure -R '^capture_window$'
ctest --test-dir build -C Release --output-on-failure -LE integration
```

WSL2 采集器回归应在 WSL2 路径中运行，避免复用 Windows 侧的 CMake 缓存。

```bash
cmake --build build-wsl-m131 --parallel 2
ctest --test-dir build-wsl-m131 --output-on-failure
```

## 后续工作

1. 在调试工作区增加规则编辑、前后窗预估、冲突提示和保存配额。
2. 将 point 事件和周期 Watch 转换为统一的条件样本，并在设备侧优先执行判断。
3. 将封存段写入 EWREC1，支持异常退出后的局部恢复和离线回看。
4. 在 Orin 上用合成事件和真实业务短测分别测量条件判断、环形缓存、后窗写入和传输的增量。
5. 将历史 session 选择和取回结果接入断线重连状态机的恢复提示。当前自动 discovery 和用户选定后的连续分页已接入，仍禁止自动选择空 spool、新旧采集器实例或不同规则版本。
