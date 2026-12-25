# M8 便携包的第三方依赖与许可材料

EmbWave 自身代码采用 [MIT 许可证](../LICENSE)。第三方组件保留各自的许可证和版权声明。**检查某个具体发行包时，请以该包根目录的 `THIRD-PARTY.md` 和 `licenses/` 为准。** 前者逐项列出文件、包版本、项目主页、许可元数据和源包位置，后者保留安装包或源码中的原件。

## 依赖范围

以下是 M8 开发机使用 MSYS2 UCRT64、Ninja 和 Release 配置实际生成的清单摘要。构建目录中的 Qt Test、编译器、CMake、Ninja、protoc 和测试程序不随便携包分发。

| 用途 | 组件及版本 | 链接方式和材料 |
| --- | --- | --- |
| Windows 界面、事件、网络 | Qt Base 6.10.1-3 | Qt6Core、Qt6Gui、Qt6Widgets、Qt6Network、qwindows、qmodernwindowsstyle 动态加载或链接。包内提供 LGPL v3、GPL v3 正文和 Qt Base 的 SPDX 清单。静态链接的 Qt6EntryPoint 启动对象按该清单的 BSD-3-Clause 选项列出 |
| SSH 和加密 | libssh2 1.11.1-2、OpenSSL 3.6.1-3 | 动态链接 libssh2 和 libcrypto，分别附 BSD-3-Clause、Apache-2.0 正文 |
| 快照解码 | [Protobuf Lite 3.21.12](https://github.com/protocolbuffers/protobuf/tree/v21.12) | 静态链接，附 BSD-3-Clause 正文。源码包另含 utf8_range 的 MIT 声明，一同保留 |
| 编译器与线程运行库 | gcc-libs 15.2.0-13、MinGW-w64 CRT、头文件与 winpthreads | libgcc、libstdc++ 和 libwinpthread 为 DLL。提供 GCC 运行库例外、GPL、MinGW-w64 运行库与头文件的相关声明 |
| 文本、图形、国际化、压缩 | Brotli、bzip2、double-conversion、FreeType、gettext、GLib、Graphite2、HarfBuzz、ICU、libb2、libiconv、libpng、MD4C、PCRE2、zlib、Zstandard | 逐文件归属和完整版本号见随包清单。包含 FreeType 署名、ICU 版本目录的 LICENSE 和 gettext 的 intl/COPYING.LIB |

本次共核对 31 个 Windows DLL 和插件，归属 21 个 MSYS2 包。另记录两项构建输入包，即 MinGW-w64 CRT 和头文件。合计 23 个 MSYS2 包与一份 Protobuf 源码树，共收集 80 份许可、附注和 SPDX 文件。文件数量随打包环境变化。

Windows 系统 DLL 和 Universal CRT 由操作系统提供。Linux 采集器使用项目自有的快照编码器，不链接桌面端 Protobuf 库。设备提供动态加载器、libstdc++、libgcc_s 和 glibc。打包脚本对两份 ELF 分别读取解释器、直接依赖和每系列最高导入符号版本。设备条件见[兼容性说明](compatibility.md)。

## 构建机核对方法

[材料收集脚本](../packaging/collect-notices.ps1) 在复制完程序、DLL、插件和两份采集器之后运行。要单独复核，可对尚未生成许可目录的暂存副本执行以下命令。`$stage` 为该副本的绝对路径。

```powershell
.\packaging\collect-notices.ps1 -Stage $stage -BuildDir .\build
```

1. 以当前 `qtpaths.exe` 所在 UCRT64 前缀为准，核对主程序与构建目录、各 DLL 与安装来源的 SHA-256。用本地 pacman 的 `files` 和 `desc` 匹配归属，读取完整版本、上游网址、包级许可和源包基名。可用 [MSYS2 的 pacman 查询方法](https://www.msys2.org/docs/package-management/) 独立复核。
2. 从每个归属包的文件列表复制实际许可文件，保留子目录。另读取 Qt Base 自带的 `qtbase-*.spdx` 以及 ICU 的独立许可路径。包级许可字段可能覆盖未分发的工具或其他模块，按实际链接项核对。Qt 的范围说明和清单格式见 [Qt 6.10 第三方组件清单](https://doc.qt.io/qt-6.10/licenses-used-in-qt.html)。
3. 从实际 Ninja 链接输入确认 Protobuf Lite 和 Qt6EntryPoint，读取 CMake 缓存中使用的 Protobuf 源码目录，校验头文件版本。版本与 [Snapshot.cmake](../cmake/Snapshot.cmake) 的固定版本一致。采用系统 Protobuf、其他编译器或生成器时，应先适配对应的依赖检查。
4. 用同一工具链下的 `readelf.exe` 检查两份采集器，无需在 Windows 执行目标文件。未知二进制、文件与安装来源不符、缺少预期许可、ELF 无法解析或旧清单已存在都会终止生成。

本轮在单独的暂存副本中使用 PowerShell 7 和 Windows PowerShell 5.1 验证了收集流程，逐项核对所有 DLL 映射和本地许可链接。使用额外 DLL、篡改后的 DLL、改名为普通文件的 EXE、缺失的 utf8_range 许可和重复生成目录做反向测试，均触发拒绝。

## 对外分发前复核

- 核对归档中的程序和许可材料与同一批构建一致。保留原始版权声明和许可正文，核查 Qt 所含第三方代码的署名。打包脚本只依据本机文件工作，不下载依赖。
- 清单中的源包链接由包基名和完整版本拼出。本次在 [MSYS2 源包索引](https://repo.msys2.org/mingw/sources/) 中核对了 23 个文件名。索引可能变化，便携包本身没有包含这些源包。公开分发前仍应核验并保存对应版本的源码、构建配方和补丁，落实接收方可持续获取所需源码的方式。
- 确认用户可以替换兼容的动态库，复核实际分发方式、随附条款及源码提供安排。参见 [Qt 的开源许可义务说明](https://www.qt.io/development/open-source-lgpl-obligations)。生成清单只完成材料收集，不能单独证明所有分发义务均已落实。
