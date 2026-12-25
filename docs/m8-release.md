# EmbWave v0.1.0 · M8 发布准备

2026-12-25 完成 Windows x64 候选便携包和双架构联调。**当前交付用于试用和评审。** 独立干净机的首次配对、实际高速业务扰动、公开分发所需的源码材料复核仍待完成。本轮只更新开发分支，不创建正式 Release。

[使用指南](user-guide.md) · [兼容性与限制](compatibility.md) · [M7.1 两轮长稳报告](m71-24h.md) · [依赖和许可](m8-dependencies.md) · [沙盒验收步骤](m8-sandbox.md)

## 交付物

打包脚本在本地 `dist/` 下产生 `EmbWave-0.1.0-M8-Windows-x64/`、同名 ZIP 和 `.zip.sha256`。解压后直接启动 `EmbWave.exe`。设备配置与工作区仍保存在原来的 Windows 用户配置目录，升级时不要覆盖原目录下的 DLL。按 F1 查看随包指南。

| 路径 | 作用 |
| --- | --- |
| `EmbWave.exe`、`qt.conf`、DLL、`platforms/`、`styles/` | Windows 桌面程序、Qt 平台和样式插件、动态依赖。文件属性和应用内都能查看版本 |
| `collectors/linux-x86_64/`、`collectors/linux-arm64/` | 受控模式的 Linux 采集器。SSH 探测架构后自动选择 |
| `docs/` | 中文使用指南、兼容条件、未交付功能和验收边界 |
| `LICENSE`、`THIRD-PARTY.md`、`licenses/` | EmbWave 自身采用 MIT，署名 Khasum。另有第三方文件归属、源码位置和许可原件 |
| `SHA256SUMS`、`verify-portable.ps1` | 逐文件完整性校验和 Windows 后端离线自检 |

本机本轮 ZIP 为 37,106,385 字节，SHA256 为 `ce2e8d28e5296464956c01de3983cf018d4384e5ac5ae4c096bde7897cd586dd`。该摘要只对应这次构建。依赖、编译结果或 ZIP 时间戳变化都会改变摘要。ZIP 未签名，校验和不能证明来源。

本轮将 Protobuf 编译诊断中的本机绝对路径改为相对路径。GCC 15.2 构建 Protobuf Lite 3.21.12 时对上游 `repeated_field.h` 给出 `-Wstringop-overread` 警告，相关回归测试均通过，后续升级依赖时仍需复核。

## 从源代码生成便携包

### Windows x64

在 MSYS2 UCRT64 中准备 GCC、binutils、Qt 6 Base、libssh2、Ninja、CMake 和 pkg-config。使用标准安装布局，保留 pacman 本地数据库、头文件、版权材料及 Qt Base SPDX 清单。桌面程序使用 C++20。本轮使用 GCC 15.2、Qt 6.10.1、libssh2 1.11.1、静态 Protobuf Lite 3.21.12。[依赖收集器](../packaging/collect-notices.ps1) 会核实实际链接输入，其他工具链要单独适配。

在仓库根目录运行 PowerShell。下列配置选用 [Snapshot.cmake](../cmake/Snapshot.cmake) 固定并校验的 Protobuf 源包，首次需下载。也可通过 `-DFETCHCONTENT_SOURCE_DIR_PROTOBUF=<已有源码目录>` 指向核对过的 v21.12 源码。

```powershell
$env:Path = "C:\msys64\ucrt64\bin;$env:Path"
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=C:/msys64/ucrt64 -DCMAKE_DISABLE_FIND_PACKAGE_Protobuf=TRUE
cmake --build build --parallel 6
$env:EMBWAVE_FAULT_WSL = 'Ubuntu-24.04'
ctest --test-dir build -LE integration --output-on-failure
```

### 两份 Linux 程序

本轮 M8 未修改采集器源码，沿用 M7.1 在 Ubuntu 20.04 GCC 9.4 上生成的 x86_64 与 ARM64 二进制，并对这批文件重新联调。以下示例在已安装本机和 AArch64 交叉编译器、目标运行库开发文件的 x86_64 Linux 环境执行。也可在对应架构上分别[原生编译](../collector/README.md)，再将两份程序放入相同的目录。在带中文或空格的路径下使用双引号。

```sh
cmake -S collector -B build/host-linux -DBUILD_TESTING=OFF -DCMAKE_BUILD_TYPE=Release
cmake --build build/host-linux --parallel 4
cmake -S collector -B build/cross-arm64 -DBUILD_TESTING=OFF -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=aarch64 -DCMAKE_CXX_COMPILER=aarch64-linux-gnu-g++
cmake --build build/cross-arm64 --parallel 4
mkdir -p build/collectors/linux-x86_64 build/collectors/linux-arm64
cp build/host-linux/embwave-collector build/collectors/linux-x86_64/
cp build/cross-arm64/embwave-collector build/collectors/linux-arm64/
```

先在本机 Linux 环境运行采集器回归。例如在 Ubuntu 24.04 上执行以下命令。推荐使用 Linux 原生文件系统构建，避免宿主机文件时间与 WSL2 时钟有差异时触发增量构建警告。

```sh
cmake -S . -B build/linux-tests -DCMAKE_BUILD_TYPE=Release -DEMBWAVE_BUILD_DESKTOP=OFF
cmake --build build/linux-tests --parallel 4
ctest --test-dir build/linux-tests --output-on-failure
```

### 打包和校验

回到仓库根目录的 PowerShell，使用已构建的程序和上述两份采集器。重复运行时请指定新的输出目录，例如 `-OutputDir dist/second`。若更换了构建目录，使用 `-BuildDir` 指向包含桌面 EXE 和 `collectors/` 的目录。

```powershell
.\packaging\stage-mingw.ps1
.\tests\portable_test.ps1 -Zip .\dist\EmbWave-0.1.0-M8-Windows-x64.zip
```

打包器检查 Windows x64、ELF 机器类型、采集器版本、受控模式和诊断字段，收集依赖及许可文件。生成 ZIP 后，在含中文与空格的目录中重新解压校验。检查进程只保留系统搜索路径，移除 Qt 环境覆盖，工作目录在包外，以 `--check-package` 启动。程序以测试模式打开三个页面和四个文档入口，不连接 SSH 或使用用户工作区。退出码 2、3、4 分别指平台、主页面、文档检查失败。

在已核对来源的解压包内运行 `.\verify-portable.ps1` 可复检，`-NoLaunch` 只查文件。核对标准包时不要在包内放入其他文件。若有意替换了兼容的 DLL，原始清单将提示差异。正常打开应用不强制运行此检查。

## 2026-12-25 验收记录

| 项目 | 证据与范围 |
| --- | --- |
| Windows 11 专业版 x64，Build 26300 | Release 非集成测试 13/13。Qt 离屏环境另用 1、1.25、1.5 三种缩放系数运行主窗口、进程、仪表盘三项测试，9/9 通过 |
| WSL2 Ubuntu 24.04 | 在 Linux 原生临时目录重新编译，采集器和负载测试 8/8，覆盖 procfs、系统、文件系统、编码、地址、受控退出及超时 |
| 双目标 SSH | Ubuntu 24.04 和 20.04，私钥认证，临时回环端口。独立采样周期、退出回看、跨设备叠图、故障隔离、重开恢复和移除配置通过 |
| Orin 短测 | 以本机已保存的同一端点主机指纹校验，密码认证。直连模式下完成架构识别、自动上传、采集器版本与 PID 核验、进程诊断、三个主页面、心跳、手动停止和配置恢复。单次观察约 17 秒，另观察停止后不自动重连。未对板卡注入断网或持续高负载 |
| Windows 便携包 | PowerShell 7 和 Windows PowerShell 5.1 复验 ZIP。120 项文件摘要通过，含 31 个 DLL 和插件、80 份归属及许可材料。验证前后实际用户配置文件摘要一致 |
| 异常验证 | 文档被改动、多出文件、重复清单项、越界路径、清单缺少 Qt 平台插件记录、ARM64 程序缺失，六项均被拒绝 |
| 干净机 | 开发机上的隔离启动和沙盒配置 XML 校验已通过。当前电脑没有 Windows 沙盒，未运行实际沙盒或独立干净机首连 |

### 双目标短时压测

本轮按 [M7.1 的复测方法](m71-diagnostics.md) 运行 120 秒，A 每秒更换约 8 个进程。A 的一次断线用 1.704 秒恢复，B 保持原会话。事件循环最大间隔 47 ms，Windows 工作集峰值 63.84 MiB。两端均无跳周期、快照丢弃、界面合并和观测序号缺口。

| 目标 | 快照数 | 平均进程数 | 采集器单核 CPU | 峰值 RSS | 平均采集耗时 | 名单缺测 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| A | 123 | 502.1 | 0.50% | 3.94 MiB | 6.21 ms | 1 帧，2 行读取时已不可见 |
| B | 124 | 45.1 | 0.06% | 3.56 MiB | 1.77 ms | 0 帧 |

本轮只做发布回归。连续 24 小时证据属于 [M7.1 第二轮](m71-24h.md)，首轮约 8 小时的停顿根因仍未查明。M8 的压测程序在跨秒判据触发时会先向标准错误写一条 `event_loop_stall` JSON，保留实际间隔、最近操作、切断与恢复计数、两端在线状态和帧序号。用临时测试副本主动等待 2.2 秒，记录到 2,243 ms 间隔并按原判据失败，正常汇总未混入异常行。该验证只证明诊断可用。

### 交付边界

AT-01～13 的已有证据和未测条件见[兼容性矩阵](compatibility.md)。AT-14 的五项选配功能未纳入本版。公开分发二进制前，仍要复核[第三方源码与补丁提供安排](m8-dependencies.md)。本轮没有做真实物理拔线、板卡掉电、Orin 全天稳定性或 CSI、雷达业务链路测试。
