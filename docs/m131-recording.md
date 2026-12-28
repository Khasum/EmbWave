# M13.1 录制基础层

当前仓库处于 M13.1 录制和 M13.2 条件捕获的连续开发阶段。已完成 EWREC1 容器、读取校验、有界异步写入队列、RecordingController、三条实时数据链路的菜单式手动录制接线，以及 ReplaySource、ReplayDecoder、逐块状态查看、Watch 波形、变量显示筛选、A/B 游标值与时间差、区间最小值、最大值、平均值、P95、P99、样本数和漏周期统计、窗口缩放、按设备时间播放与暂停、0.25 到 4 倍速率选择、回到最新、采集点事件按时间定位、源码位置元数据、只读源码位置页、源码行只读预览、frame-config 配置封存、只读连续时间线和双帧对比。M13.2 已新增传输无关的条件捕获核心，支持预触发历史、阈值比较、后窗、重复冷却和中断原因。实时 PointPanel 规则编辑和条件段写入桥接已接入，设备侧缓存、spool 历史会话发现以及显式跨 collector 取回已接入。监控 Session 恢复且进程身份和 Build ID 匹配时，DebugPage 会自动重建只读通道，采集点和 Watch 订阅仍需重新确认。历史 session 的首个选择保持显式，选定后按页连续取回并在录制或身份失效时停止。

## 已实现的容器

desktop/recording.h 和 desktop/recording.cpp 提供 RecordingWriter 与 RecordingReader。

文件结构如下：

1. 20 字节头部，包含 EWREC1 标识、格式版本、JSON 元数据长度和 CRC32。
2. 连续分块，每块包含类型、标志、序号、设备单调时间、载荷长度、载荷 CRC32 和原始载荷。
3. 16 字节封存尾部，包含 EWEND1 标识和有效块数量。

当前块类型为 Snapshot、FastEwf、PointJson、Config、Marker、Gap 和 M13.2 的 ConditionJson。条件段是自描述 JSON，保存规则、窗口完整性和样本。其他原始载荷不重新编码，后续回放可以复用 LiveModel、FastHistory 和 PointGroup 的现有校验入口。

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

当前可以从桌面端点击开始或停止录制，也可以打开 EWREC1 文件查看原始块、状态、序号和设备时间定位。ReplayDecoder 已复用 LiveModel、FastHistory 和 PointHistory 的校验入口，点事件只有在匹配的 `GROUP` 计划、局部变量目录、字段数量、计数器和时间顺序全部通过时才标为有效。回放窗口的 Watch 页显示已解码变量曲线、样本数、速率、漏周期和当前窗口，变量菜单可以逐项显示或隐藏，也可以全部显示或隐藏。跟随当前记录开关关闭后，播放和定位不会移动 Watch 时间视窗。滚轮可以按离散档位缩放时间窗口，播放按钮按相邻原始记录的设备时间推进，暂停后可继续，速度可选 0.25、0.5、1、2 和 4 倍，“回到最新”定位到最后一个记录块。左键设置 A 游标，右键或 Shift 加左键设置 B 游标，摘要显示吸附后的设备微秒时间、可见变量值和 A 到 B 的时间差。两个游标建立区间后，页面按原始样本计算可见变量的最小值、最大值、平均值、P95、P99、样本数和漏周期或缺测计数，百分位采用 nearest-rank，平均值可能有数值舍入，漏周期仍包含带缺口的当前样本。采集点页按 tag 展示事件序号、设备时间、间隔、CPU 与变量值，单击事件会定位到对应设备时间的原始记录并刷新其他面板，双击仍可打开源码预览，缺测字段显示为 `<缺测>`。point-config 同时保存采集点的源码路径、行号和指令文本，回放窗口的源码位置页双击本机文件会打开只读源码预览并定位到封存行号，预览中仍可请求系统编辑器打开。连续时间线只使用封存的 frame-config 和已校验事件重建 FrameHistory，旧录制没有 frame-config 时明确提示无法重建，不按时间邻近猜测。更完整的离线工作区仍待后续提交。

## 验证

Windows Release 下非集成 ctest 为 29/29 通过，recording 与 replay 测试覆盖容器、配置、时间索引、Gap、Watch、PointHistory、FrameHistory、FrameCompareDialog 和逐块状态。WSL2 的 Linux 采集器回归为 13/13 通过。本阶段尚未在 ARM64 Orin 上运行，Orin 当前 SSH 连接超时。
