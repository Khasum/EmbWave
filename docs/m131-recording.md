# M13.1 录制基础层

当前仓库处于 M13.1 开发阶段。已完成 EWREC1 容器、读取校验、有界异步写入队列、RecordingController、三条实时数据链路的菜单式手动录制接线，以及 ReplaySource、ReplayDecoder 和带逐块状态快照的只读录制查看窗口。回放窗口已增加 Watch 波形页和采集点事件表，复用 FastHistory 与 PointHistory 的校验结果。源码联动、连续时间线、示波器游标和双帧比较的完整离线工作区仍待后续提交。

## 已实现的容器

desktop/recording.h 和 desktop/recording.cpp 提供 RecordingWriter 与 RecordingReader。

文件结构如下：

1. 20 字节头部，包含 EWREC1 标识、格式版本、JSON 元数据长度和 CRC32。
2. 连续分块，每块包含类型、标志、序号、设备单调时间、载荷长度、载荷 CRC32 和原始载荷。
3. 16 字节封存尾部，包含 EWEND1 标识和有效块数量。

当前块类型为 Snapshot、FastEwf、PointJson、Config、Marker 和 Gap。原始载荷不重新编码，后续回放可以复用 LiveModel、FastHistory 和 PointGroup 的现有校验入口。

## 安全和恢复语义

- 元数据限制为 4 MiB，单块限制为 64 MiB，文件限制为 2 GiB。
- 头部校验失败或格式版本未知时拒绝打开。
- 尾块长度不足时保留前序完整块，并标记 truncated。
- 块 CRC 错误时停止扫描，保留前序完整块，并标记 corrupt。
- 尾部数量不一致或封存后仍有额外数据时标记 corrupt。
- QSaveFile 负责正常停止时的原子提交。写入失败会取消临时文件，不覆盖已有正式文件。
- 容器只保存调用方提供的元数据和原始载荷，不写入密码、私钥、源码或 ELF 文件。

## 异步写入队列

RecordingQueue 使用独立线程写入 RecordingWriter。生产者只复制载荷到有界队列，队列上限为 2,048 块和 64 MiB。队列满、载荷过大或磁盘写入失败时返回失败并累计 dropped，业务通道不会等待磁盘。RecordingController 为每次成功录制生成单调序号，并在后续可入队时补写 Gap 块，记录被丢弃的数量和原因。

桌面端的“录制”菜单提供开始、停止和打开操作。首版一次只绑定当前选中的设备，元数据写入会话 ID、架构、采集器版本和用户提供的设备别名，不写入 SSH 地址、密码、私钥、源码或 ELF。停止时等待有界队列排空并原子封存文件，磁盘失败会给出明确错误。目录、FAST 计划和点计划作为低频 Config 块保存，开始录制时也会补写当前已知的配置，便于回放时恢复校验上下文。

## 时间索引

RecordingReader 在打开时顺序验证完整块并建立内存索引。lowerBoundDeviceNs() 可定位第一个设备时间不小于目标值的块。索引按写入顺序保存，真实回放接入时还需要结合各通道的序号和配置块。

## 当前接入边界

本阶段已把三条实时数据链路接入 RecordingController 和 RecordingQueue：

- Session 的系统 protobuf 快照。rawFrame 在 SSH 工作线程上于 LiveModel 校验成功后触发，直接进入有界队列。
- DebugPage 的 EWF1 高速 Watch 批次。rawFastBlock 在 GUI 线程上于 FastHistory 校验成功后触发，设备时间取本批次最后一个有效行。
- PointPanel 的点事件 JSON 和 FrameHistory 配置。rawEvent 在 GUI 线程上于 JSON 解码后触发，事件批次取第一个事件的设备时间，握手和配置帧的时间为 0。

当前可以从桌面端点击开始或停止录制，也可以打开 EWREC1 文件查看原始块、状态、序号和设备时间定位。ReplayDecoder 已复用 LiveModel、FastHistory 和 PointHistory 的校验入口，点事件只有在匹配的 `GROUP` 计划、局部变量目录、字段数量、计数器和时间顺序全部通过时才标为有效。查看窗口的详情面板同时显示截至当前块的累计状态和文件最终汇总，不会把后续记录的状态冒充为当前块，也不会补齐 Gap。Watch 页显示已解码变量的离线曲线、样本数、速率和漏周期。采集点页按 tag 展示事件序号、设备时间、间隔、CPU 与变量值，缺测字段显示为 `<缺测>`。下一步是把这些数据接入离线设备页、示波器游标、连续时间线及双帧比较视图，并补充断线结束标记。

## 验证

Windows Release 下非集成 ctest 为 27/27 通过，recording 测试覆盖正常三块记录、元数据校验、时间索引、尾部截断、载荷 CRC 损坏、未知版本拒绝、异步队列封存、RecordingController 序号和 Session rawFrame 回调，replay 测试覆盖顺序游标、混合通道时间索引、Gap 保留、时间定位、Watch 目录、FAST 配置、点计划、局部变量目录、PointHistory 事件解码、逐块状态快照和详情面板渲染。WSL2 的 Linux 采集器回归为 13/13 通过。本阶段尚未在 ARM64 Orin 上运行，Orin 当前 SSH 连接超时。
