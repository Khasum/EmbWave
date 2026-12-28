# embwave-collector · M12.2

**M12.2 双帧比较配套采集器。** 桌面端与采集器均为 0.8.1。在仓库根目录启用 `EMBWAVE_TEST_HW_BREAKPOINTS=ON` 并开启测试，额外构建单线程定时样例 `point-impact` 和双线程 TCP 回环样例 `point-tcp`。这两个程序仅用于测试，不随上位机部署。详见[实测数据和复现命令](../docs/m115-point-impact.md)。

**M11.4 帧关联。** 上位机用已有的命中时间、点编号和所选变量进行同帧分析。关联操作在 PC 上完成，无需新增协议或设备端轮询。三线程样例为 `point-frames`。详见[使用步骤](../docs/user-guide.md#46-按帧号查看跨线程阶段耗时)和[双平台实测](../docs/m114-frame-correlation.md)。

**M11.3 多点采集。** `--point` 通道新增 `SLOTS` 和 `GROUP`。一次配置 1～16 个采集点，每个点绑定一条指令和一个线程实例，独立指定抽样间隔和快照变量。支持按编号卸载，启动失败会释放本组资源。详见[协议与实测](../docs/m113-multipoint.md)。

**M11.2 命中快照。** 在单点通道发送 `LOCALS BUILD_ID FILE_OFFSET` 查看当前指令的局部变量及参数。ARM 可同时选择 1～8 个变量 ID。各字段从同次命中的通用寄存器或有限栈副本还原。只返回指定数值，缺测为 null。详见[协议、限制和实测](../docs/m112-local-snapshots.md)。

**M11.1 单点事件。** `--point PID START_TICKS BOOT_ID` 核对主程序映像和线程身份。显式确认后在一个 TID 上启用一个 Perf 硬件执行断点，输出设备单调时间、CPU 和计数。支持每 N 次命中抽样、显式卸载和异常释放。无自动提权，无需 Uprobe。协议和双平台验证见 [M11.1 单点采集](../docs/m111-source-points.md)。

**M13.3 设备侧条件缓存核心。** 采集器在带变量的分组采集点上提供实验性的 `CONDITION TAG FIELD COMPARATOR THRESHOLD PRE_NS POST_NS COOLDOWN_NS REPEAT [CAPACITY]` 指令和 `CONDITION-OFF TAG` 停止指令。设备维护按样本数和字节数双重有界的预触发历史，并输出 `condition-segment` JSON 旁路帧。`FIELD` 是该点已选变量的零基索引，比较器取 1 到 5，时间单位为设备单调时钟纳秒。当前仍保留原始 PointJson，支持能力的桌面端会自动优先发送此指令，旧采集器继续使用兼容路径。无硬件的 `condition_capture_benchmark` 覆盖 1/5/10 kHz、0/1/4/8 字段和 0/1/10/100% 命中率。条件缓存自身异常会输出 `condition-failed` 并停用旁路，普通点采集继续运行。

**M13.4 SpoolStore 核心。** `spool_store.{h,cpp}` 提供与 Point 通道和 Qt 无关的 Linux 条件段落持久化组件。调用方为每个进程实例提供 PID、启动 tick、Boot ID、构建 ID 和会话随机数，组件按身份生成独立文件，写入完整身份头、单调递增序号、设备时间戳、载荷长度及 CRC32。`open` 会恢复并校验已有文件，`append` 对完成的 `condition-segment` 进行有界追加，`read` 支持按序号和字节数分页，`clear` 显式清空。每个文件上限由 `maxBytes` 和 `maxSegments` 同时约束，超限从最早段落淘汰，文件权限固定为 `0600`，目录创建或收紧为 `0700`。CRC、截断、身份和权限错误均返回失败，不会静默使用损坏数据。

该组件是单写者、后台 sidecar 存储，当前 M13.4 通过有界队列接入 Point 的条件段输出，不在硬件断点命中线程或 Perf ring 解析的同步路径中执行磁盘写入。每次成功追加都会重写临时文件、`fdatasync` 后原子替换，适合后台条件段落落盘，不能直接当作高频实时路径。 LIST/GET/CLEAR 回执还返回 `enqueued`、`written`、`dropped`、`queueDropped`、`writeFailed`、`pending` 和 `pendingBytes`，用于区分已入队、已落盘、队列拒绝、写盘失败和当前积压。后台仍有积压时，控制命令会快速返回“请稍后重试”，不会等待 `fdatasync` 阻塞 Perf ring 排空。采集器控制通道支持 `CONDITION-SPOOL LIST [AFTER LIMIT MAX_BYTES]`、`GET [AFTER LIMIT MAX_BYTES]` 和 `CLEAR`。分页默认 64 条、256 KiB，单次最多 256 条、512 KiB。`LIST` 返回元数据，`GET` 返回的 `payload` 是一个 JSON 字符串，内容是原始 `condition-segment` JSON。目录必须由受信任用户提供，当前实现会对目录执行 `chmod 0700`，调用方应避免把 spool 目录放在不受信任的共享路径。无 Qt 单测为 `collector_spool_store`，协议回归为 `collector_spool_protocol` 和 `collector_spool_protocol_restart`，覆盖权限、CRC 损坏、截断、身份隔离、段数淘汰、列表、分页、`clear`、同一采集器生命周期内的 LIST/GET/CLEAR，以及停止首个 collector 后由第二个 collector 发现并读取非空旧 session。`SpoolStore::discover` 已提供只读的同设备进程实例目录扫描，它只接受经过 EWSP 头和完整 PID、启动 tick、Boot ID、Build ID 校验的普通 `0600` 文件，并返回会话 nonce 与文件元数据。发现结果包含文件大小、修改时间和是否存在记录的轻量标记，仍需通过完整身份 `open()` 再做载荷 CRC 校验。采集器控制通道现在支持 `CONDITION-SPOOL DISCOVER` 和 `CONDITION-SPOOL GET-SESSION <NONCE> [AFTER LIMIT MAX_BYTES]`，历史读取只在没有活动采集点时执行。桌面端“发现历史段”入口需要用户显式选择 session nonce，并要求当前设备正在进行 EWREC 录制，历史段会通过单独回调写入当前录制。监控 Session 恢复且目标 ProcessKey 与旧 Build ID 匹配时，DebugPage 会自动重建只读调试通道，采集点和 Watch 订阅不会自动重装。用户重新打开点通道后，桌面端只自动发送一次历史 session discovery，仍由用户选择 session nonce 后才开始连续分页取回，避免自动选中空 spool、旧规则和不同 collector 实例。分页仅在 Ready 状态执行，录制或身份失效会停止。

**M10 调试工作区。** 增加独立 `--watch-info PID START_TICKS BOOT_ID`、外部调试文件解析和 `FAST` 批量订阅，沿用只读授权边界。协议与复现见 [M10 工作区](../docs/m10-workspace.md) 和 [性能报告](../docs/m10-performance.md)。

在 Linux x86_64 和 AArch64 上以前台普通用户进程运行。一次启动对应一个采集会话。读取 procfs、sysfs 和本地挂载点，无需更改业务程序。默认采集不打开监听端口，不读取完整命令行、环境变量、业务报文或其他进程内存。

**M9 变量观察。** 桌面端在用户打开变量波形时另启 `--watch PID START_TICKS BOOT_ID` 通道，只订阅目标主程序 DWARF 目录中的数值。直接观察需要相应调试权限。若系统仅允许父进程调试子进程，可在允许启动业务的 Linux 终端手动执行 `./embwave-collector --watch-run ./program [args...]`，由父进程向本机同 UID 的观察端提供此实例的只读订阅。无需打开网络端口或更改系统调试策略。详见[操作与边界](../docs/user-guide.md)和[变量协议](../docs/m9-watch.md)。

## 在目标 Linux 上构建

构建局部快照功能需 elfutils 与 libelf 开发头文件（Ubuntu 的 `libdw-dev`、`libelf-dev`）。若使用 SDK，传入 `-DEMBWAVE_DW_INCLUDE_DIR=/path/to/usr/include`。运行时通过设备上的 `libdw.so.1` 解析。缺少开发头文件的构建仍可监控和采集事件，不能生成带快照功能的 Windows 便携包。

要求 C++17、CMake 3.16 及以上版本。已验证 GCC 9.4 与 13.3。Linux 根工程默认仅构建采集器，Qt 桌面端由 `EMBWAVE_BUILD_DESKTOP` 控制。以下命令从仓库根目录运行，兼容 Orin 上的 CMake 3.16。

```sh
cmake -S . -B build-linux -DCMAKE_BUILD_TYPE=Release
cmake --build build-linux --parallel 2
(cd build-linux && ctest --output-on-failure)
build-linux/collector/embwave-collector --version
build-linux/collector/embwave-collector --count 3 --interval-ms 1000
```

只复制 `collector/` 目录到目标机也能单独构建。在该目录运行下列命令，无需 Python、Qt 或 Protobuf 开发包。

```sh
cmake -S . -B build -DBUILD_TESTING=OFF -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 2
./build/embwave-collector --help
```

跨机传输源文件时，先检查两台机器的时钟。如果压缩包里的修改时间超前，可将源码提取到新的临时目录，使用 `tar -mxf` 采用目标机当前时间。传输 ELF 文件后若丢失执行位，可使用 `chmod 700 embwave-collector`。

## 输出和预览

| 参数 | 行为 |
| --- | --- |
| `--count N` | 默认 1。0 表示持续采集，直至收到停止信号或输出断开 |
| `--interval-ms N` | 全量快照周期，500～5000 毫秒，默认 1000。文件系统按至少 10 秒间隔刷新 |
| `--format jsonl` | 默认格式，每行一个 UTF-8 JSON 对象，原始计数值使用整数 |
| `--format protobuf` | stdout 二进制流，需使用无伪终端的管道或文件重定向 |
| `--managed` | 桌面受控模式。从 stdin 接收以换行结尾的 PING、STOP 和 PATHS，控制流关闭或 15 秒无心跳时退出 |
| `--system-only` | 资源对照测试用。跳过进程遍历，保留系统指标和采集器自身 CPU、RSS。进程、线程计数为零，进程表标记不完整，关闭路径订阅。桌面正常连接默认仍采完整表 |
| `--version`、`--help` | 版本与用法 |

首帧只建立差分基线，速率从第二帧开始出现。JSONL 的缺测标为 `null`，命令行预览显示 `-`。标准错误仅用于诊断。退出码 0 表示正常结束、停止或读端关闭，1 表示运行故障，2 表示参数错误。

**Linux 本地预览** 可在项目根目录执行下列命令。预览工具需要 Python 3.8 以上版本，仅使用标准库。

```sh
build-linux/collector/embwave-collector --count 10 | python3 tools/preview.py --interface eth0 --process embwave
```

**Windows 远程预览** 需要本机 Python 和 OpenSSH。指定已编译的 Linux 目标文件，首次连接请核对 SSH 主机指纹。可用 `--known-hosts FILE` 限定已核对的密钥文件并拒绝未知密钥。临时目录在设备 `/tmp` 下，需要可写、允许执行。命令默认采 10 帧，远程预览的 `--count` 范围为 1～3600。脚本在设备端使用 shell 临时文件，结束时尝试清理，中断后应检查是否有本会话残留。

```powershell
python tools/preview.py --target user@device --binary build/collectors/linux-arm64/embwave-collector --interface eth0 --mbit --process adc --count 20 --interval-ms 500
```

将 `user@device` 换为目标。x86_64 可改用 `build/collectors/linux-x86_64/embwave-collector`。也可以将 `--binary` 指向自己构建并复制到 PC 的 ELF 文件。预览按 PID 或内核短进程名子串筛选，最多列出 5 条。筛选在 PC 完成，设备仍上报完整快照。系统可能把采集器短名称显示为 `embwave-collect`。默认网速单位为 MB/s，`--mbit` 切换到 Mbit/s。

## M5 按需读取可执行文件路径

普通命令行采集和受控模式首次采样均不读取可执行文件路径。受控采集器会在快照中标记 `collector.supports_paths=true`。客户端只有在当前会话确认此能力后才能发送订阅。旧版采集器缺少该标记，仍能提供基础进程指标。

- 控制通道使用 ASCII，每条指令以单个 LF 结尾。`PATHS 42:15710 180:15742` 将订阅替换为两个进程实例。每项为十进制 PID 和 Linux 启动 tick，取当前采集会话中的 `pid` 和 `start_ticks`。一次最多 16 项，单独发送 `PATHS` 即可取消全部订阅。非法指令会结束受控会话。仅 `PING` 续期，`STOP` 停止采集。
- 采集器只对两个字段均匹配的实例读取 `/proc/<pid>/exe` 符号链接，与 `stat` 和 `status` 使用同一进程目录描述符。每条路径最多 4095 个原始字节，不打开目标文件。PID 复用后，新实例不会继承旧订阅。
- 未订阅时省略 Protobuf 字段 `Process.exe_path`，JSONL 为 `null`。已订阅但权限不足、内核线程无映像、链接消失或路径过长时传空字符串，基础指标和进程表完整性不受影响。成功时传路径文本，保留内核附加的 ` (deleted)` 标识。非法 UTF-8 字节使用替代字符显示。路径只供辨认，不能单独作为进程身份。

## M7.1 进程名单缺测诊断

JSONL 和 Protobuf 在 `process_diagnostics` 中报告本帧统计。旧版缺少该对象时，具体原因未知。诊断复用现有的目录遍历、文件与链接读取结果，只增加计数和标记，不额外列出失败的 PID、路径或账号。

| 计数 | 含义 |
| --- | --- |
| `vanished` | 枚举后访问 PID 目录或 stat 返回 ENOENT / ESRCH。进程退出、可见性变化都可能触发，不能单凭它判定退出 |
| `denied` | 访问 PID 目录或 stat 时权限受限，返回 EACCES / EPERM |
| `read_error` | 其他打开或读取错误，以及 stat 空读 |
| `malformed` | stat 字段无法解析、数值超范围或 PID 不匹配 |
| `capped` | 已达到进程行数上限，后续枚举的 PID 未再尝试读取 |
| `duplicate` | 同一轮出现重复 PID，去重时移除的行数 |

以上六项互斥，相加等于 `skipped_processes`。目录打不开、枚举中断或未找到任何 PID 且无显式跳过时，`scan_failed` 为真。全表模式未找到采集器行时，`self_missing` 为真。`--system-only` 会设置 `disabled`，此时其余诊断项均为零或假。任一标记为真或发生跳过时，`processes_complete` 为假。完全不可见的进程无法计数。

元数据缺测单独统计，范围仅限保留的行。`uid_missing` 统计有效 UID 缺失，`path_missing` 统计已请求但未取得可执行文件路径的行。未请求的路径不计入。这两项均不改变名单完整性。

## 快照语义

- M7.1 读完 Linux `CLOCK_MONOTONIC` 后紧接着读取 `CLOCK_MONOTONIC_RAW`，单位为纳秒，分别写入 `monotonic_ns` 和 `monotonic_raw_ns`。原始时钟读数仅用于诊断。若接口不可用或调用失败，后者在 JSONL 中为 `null`，在 Protobuf 中省略。只比较同一采集会话内两种时钟各自的增量，不能直接相减绝对值。调度、`elapsed_ns` 和各项速率仍使用 `CLOCK_MONOTONIC`。两次读数不完全同时，虚拟化和调度也会影响短期测量。
- 全表模式保留前 32,768 个可读取实例，超限或漏读时累计到本帧的 `skipped_processes` 并将 `processes_complete` 设为假。超限时采集器本身也可能不在表中，缺测的自身开销不能当作零。
- 网卡计数器仍逐帧读取。网卡地址按 Linux 路由 Netlink 的链路和地址通知刷新，网卡身份或状态变化也会强制重读，最长约 30 秒复核一次。订阅失败时逐帧查询。该套接字只接收本机内核通知，不占用 TCP 或 UDP 端口。

- 每帧带版本、会话标识、序号、单调时钟纳秒、实际经过时间及配置周期。只在同一会话内做差分。过期的采样时隙跳过并计数。每帧重复主机元数据，便于独立分析。
- 整机和分核 CPU 取八项 tick 增量之和，扣除 idle 和 iowait，guest 不重复计入。原始数组及分项比例的顺序见 [snapshot.proto](../protocol/snapshot.proto)。分核峰值由 PC 对历史窗口计算。
- 系统已用内存采用 MemTotal 减 MemAvailable，缓存取 Cached。Swap 总量为零和字段不可用分别表示。字节数使用目标机页大小及内核报告的 KiB 换算。
- 进程身份用设备、Boot ID、PID 和启动 tick 共同确定。Boot ID 不可用时只在本会话比较。启动后秒数可用 `uptime_sec - start_ticks / clock_ticks` 求得。CPU 仅统计自身 utime 和 stime，每个满载逻辑核为 100%。UID 为有效 UID，名称来自 comm，RSS 为内核近似值，VIRT 单列。
- `processes_complete=false` 表示本次名单不完整或未启用枚举。PC 不应据此推断退出。账户的 procfs 可见性决定进程范围。相邻采样之间的短进程可能被漏掉。
- 按网卡分别返回 RX、TX、包、错误和丢弃累计量。速率为字节增量除以单调时间差。首次、接口改变或计数倒退时重建相应基准。MB/s 除数为 1,000,000，Mbit/s 除数为 125,000。SSH 流量也可能计入业务网卡，网卡吞吐量不能等同于某个进程的吞吐量。
- 文件系统按本地类型白名单读取，避免遍历网络、FUSE、autofs 和常见伪挂载。容量使用 statvfs，已用为总块数减空闲块数，可用取非特权用户可用块数。百分比是已用除以总量，受保留块影响可与 df 不同。读取错误附原因并省略容量。缓存时间见 `filesystems_sample_ns`。不要跨绑定挂载累加。
- `sample_us` 为读取快照耗时，不含编码、写出和 SSH。自身 CPU 和 RSS 取自同批进程表。同步发送时无额外发送队列，`dropped_snapshots` 为 0，`skipped_intervals` 单独记录调度跳过的周期。输出管道持续堵塞约 15 秒会报错退出。详见 [M3 会话协议](../docs/m3-ssh.md) 和 [M4 采样周期设置](../docs/m4-fleet.md)。

## Protobuf 互操作验证

[snapshot.proto](../protocol/snapshot.proto) 定义 M2 的单向快照。每帧开头为 4 字节大端无符号长度，接下来是对应长度的 Protobuf 负载，上限 16 MiB。字段缺失表示无有效值，重复项缺失解析为空列表。采集器仅编码 schema 需要的字段类型。用独立生成的解码器复核，避免板端引入运行库。JSONL 为诊断格式，保持原始数值类型。

下例在有 Python、grpcio-tools 和 protobuf 的 Linux 开发环境执行。正式采集器无需这些 Python 依赖。

```sh
mkdir -p build-linux/generated
python3 -m grpc_tools.protoc -Iprotocol --python_out=build-linux/generated protocol/snapshot.proto
build-linux/collector/encode_test build-linux/pair.bin build-linux/pair.jsonl
PYTHONPATH=build-linux/generated python3 tests/proto_check.py build-linux/pair.bin --jsonl build-linux/pair.jsonl
build-linux/collector/embwave-collector --format protobuf --count 31 > build-linux/live.bin
PYTHONPATH=build-linux/generated python3 tests/proto_check.py build-linux/live.bin
```

配对样本刻意包含非法 UTF-8、控制字符、64 位整数边界和失效挂载，只用于解码比对。性能统计请使用正常连续采样文件。真实快照可能包含进程名、主机及地址、已订阅进程的可执行文件路径等信息，避免提交到仓库或公开发送。

可选的 [load_probe.py](../tests/load_probe.py) 仅在空闲测试机上手动运行。以可写本地临时目录为工作路径，执行 `python3 /path/to/tests/load_probe.py /path/to/embwave-collector`。它会短暂启动一到两个低优先级压缩线程，触碰约 8 MiB 内存，并分配和回收 2 MiB 临时文件空间。详见 [M2 实测记录](../docs/m2-validation.md)。
