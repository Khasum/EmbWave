# M15 发布评审与兼容性记录

## 验证范围

M15 汇总组合故障、长时间运行、目标机负载、第三方依赖材料、安装布局、便携包校验和升级兼容。每项结果区分已验证、受环境限制未验证和需要具备能力的设备补测。

## 依赖材料

Windows 便携包沿用 [M8 依赖与许可材料](m8-dependencies.md)、`packaging/collect-notices.ps1` 和 `packaging/verify-portable.ps1`。发布包必须保留 `THIRD-PARTY.md`、`licenses/`、`LICENSE`、Qt 插件材料和对应版本的 SHA-256 清单。Linux 采集器只依赖目标系统的动态加载器、glibc、libstdc++、libgcc_s，以及启用局部变量功能时的 `libdw.so.1`。没有 `libdw.so.1` 的构建仍可发布基础系统、进程和采集点能力，桌面端必须显示局部变量能力不可用。

本轮 M15 包中的 x86_64 collector 未链接 `libdw.so.1`，ARM64 collector 含该能力。上位机应按采集器能力字段提示局部变量功能状态，不能把两个架构的能力差异误报成连接失败。

本阶段不把构建机的 Qt、CMake、Ninja、编译器、测试程序和 Protobuf 工具带入目标机包。依赖版本、许可证正文和源包定位仍以实际构建包的清单为准。

## 版本和协议契约

`tools/release_check.py` 检查以下契约。

- 顶层桌面工程和 Linux 采集器使用相同的 `0.8.1` 版本
- 快照 `schema_version` 仍为 `1`
- `Snapshot.scheduler` 保持可选字段，旧上位机可以忽略新调度字段
- Linux 采集器分别确认为 little-endian 64 位 x86_64 和 AArch64 ELF
- CMake 安装结果包含 `bin/embwave-collector`
- 便携包 `SHA256SUMS` 与实际文件集合一致，禁止重复、越界和未列出的文件

复现命令如下。

```powershell
python tools/release_check.py --root . `
  --x86-collector build/collectors/linux-x86_64/embwave-collector `
  --arm64-collector build/collectors/linux-arm64/embwave-collector
```

```bash
cmake --install build-wsl-m145 --prefix build-wsl-m145/install-m15
python3 tools/release_check.py --root . --install-prefix build-wsl-m145/install-m15
```

当前验证已经通过两个架构的 ELF 检查、源码协议检查和 Linux CMake 安装检查。 Windows M15 便携包的 `portable_test.ps1` 和 `tools/release_check.py --package-dir` 也已通过。

## 便携包和升级兼容

现有 Windows 便携包校验脚本对 `EmbWave-0.7.1-M11.5-Windows-x64` 基线包通过，清单包含 125 个文件。升级时必须在独立目录解压，不能覆盖旧包。`verify-portable.ps1` 会校验完整文件集合、SHA-256、Qt 平台插件和 `EmbWave.exe --check-package`。

新 M15 包必须使用 Release 构建，并在打包前确认 `EMBWAVE_MILESTONE` 已更新到 M15。当前源码的 milestone 已切换为 M15，重新配置并构建后才可把生成的包作为 M15 发布物。版本号、milestone、桌面程序和两份采集器必须满足同一版本契约，并在正式分发前建议由同一 Release 流水线重建。M15 本轮使用了已验证的 0.8.1 ARM64 collector 和当前 M15 x86_64 collector，采集器实现本身未在 M15 改动。采集器的 `libdw.so.1` 为按构建能力选择的可选依赖，不能把缺少该库的基础采集器误判为架构错误。

升级兼容规则如下。

- 新上位机连接旧采集器时，缺少 `scheduler`、资源诊断或调试扩展字段应保持不可用状态
- 新采集器连接旧上位机时，旧上位机忽略未知协议字段，基础快照仍可显示
- 不能混用不同版本的源码位置元数据、调试文件和采集器
- 同一设备的断线重连必须重新核对设备架构、collector 版本、进程实例和构建标识

## 已验证和待补测

长稳、组合故障和 Orin 负载对照的测试明细见 [M15 稳定性记录](m15-stability.md)，本页只保留对发布门禁有影响的结论。

| 项目 | M15 状态 |
| --- | --- |
| 版本、schema 和双架构 ELF 契约 | 已通过 `tools/release_check.py` |
| Linux CMake install 布局 | 已通过 WSL2 安装检查 |
| 旧 Windows 便携包完整性 | 已通过 125 文件清单校验 |
| 新 M15 Windows Release 便携包 | 已从当前 M15 Release 桌面构建生成 `dist/m15-package-run4/EmbWave-0.8.1-M15-Windows-x64.zip`。125 文件清单、SHA-256、篡改和缺文件检测均通过，ZIP SHA-256 为 `17087ee30c64827fc3034b6f3bb642af470da62e999acca26562225630688820` |
| WSL2 长稳 | 已完成 120 秒、120 帧短稳，不能代替 24 小时或真实板卡结论 |
| Orin 高速业务负载 | 已完成 200/375 MB/s loopback 与采集器并行短测，真实 CSI/DMA/物理网口仍待补测 |
| 具备 perf tracepoint 的设备上的真实调度事件流 | 当前 WSL2 和 Orin 均不具备条件，保持未验收 |

## 发布阻断条件

缺少许可材料、版本不一致、协议 schema 变更未说明、便携包清单不完整、collector 架构错误、安装目录缺少采集器或升级后仍连接旧进程实例时，不应生成 M15 发布包。`main` 合并前应保留本记录、完整测试日志和构建工具链信息。
