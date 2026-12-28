# M13.1 录制基础层

当前仓库处于 M13.1 开发阶段。已完成 EWREC1 容器、读取校验、有界异步写入队列，以及 Session、DebugPage 和 PointPanel 三条实时链路的原始回调接口。录制按钮、RecordingQueue 接线和离线回放页面仍待后续提交。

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

RecordingQueue 使用独立线程写入 RecordingWriter。生产者只复制载荷到有界队列，队列上限为 2,048 块和 64 MiB。队列满、载荷过大或磁盘写入失败时返回失败并累计 dropped，业务通道不会等待磁盘。当前还没有把 dropped 自动编码为 Gap 块，实时链路接入时必须补上这一步。

## 时间索引

RecordingReader 在打开时顺序验证完整块并建立内存索引。lowerBoundDeviceNs() 可定位第一个设备时间不小于目标值的块。索引按写入顺序保存，真实回放接入时还需要结合各通道的序号和配置块。

## 当前接入边界

本阶段已为三条实时数据链路提供原始回调，但尚未把它们接入 Writer：

- Session 的系统 protobuf 快照。rawFrame 在 SSH 工作线程上于 LiveModel 校验成功后触发，消费者必须快速复制或入队。
- DebugPage 的 EWF1 高速 Watch 批次。rawFastBlock 在 GUI 线程上于 FastHistory 接收前触发，消费者不得执行磁盘写入。
- PointPanel 的点事件 JSON 和 FrameHistory 配置。rawEvent 在 GUI 线程上于 JSON 解析前触发，消费者不得阻塞界面。

因此当前不会声称已经能从桌面端点击开始录制，也不会声称已经能离线打开 M12.2 双帧比较。下一步需要把三类回调绑定到每个调试会话的 RecordingQueue，补充脱敏会话配置、断线和丢块 Gap 记录，再接入 ReplaySource 和只读离线工作区。

## 验证

Windows Release 下非集成 ctest 为 24/24 通过，recording 测试覆盖正常三块记录、元数据校验、时间索引、尾部截断、载荷 CRC 损坏、未知版本拒绝、异步队列封存和 Session rawFrame 回调。WSL2 的 Linux 采集器回归为 12/12 通过。本基础层尚未在 ARM64 Orin 上运行，Orin 当前 SSH 连接超时。
