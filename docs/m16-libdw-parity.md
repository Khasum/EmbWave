# M16 collector libdw 能力一致性

## 目标

M16 的正式安装包要求 Linux x86_64 与 ARM64 collector 都具备局部变量观测能力。两份 ELF 必须使用同一版本契约，并包含运行时加载 `libdw.so.1` 的能力标记。缺少 `libdw.so.1` 的基础采集器仍可用于系统和进程监控，但不能进入 M16 正式包。

## 构建

在 WSL2 中，构建机可以不修改系统包管理状态，下载并解压 elfutils 开发包到临时目录。

```sh
mkdir -p /tmp/embwave-libdw-debs
cd /tmp/embwave-libdw-debs
apt-get download libdw-dev libelf-dev
mkdir root
dpkg-deb -x libdw-dev_*.deb root
dpkg-deb -x libelf-dev_*.deb root
```

使用解压出的头文件构建 x86_64 collector。

```sh
cd /mnt/c/Users/HK/Desktop/文案脚本/embwave
cmake -S . -B build-wsl-m16-dw -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DEMBWAVE_DW_INCLUDE_DIR=/tmp/embwave-libdw-debs/root/usr/include
cmake --build build-wsl-m16-dw --parallel 4
```

ARM64 必须使用 Orin 或 ARM64 构建机上的相同源码和 elfutils 开发包进行构建。不能把 x86_64 ELF 复制后改名为 ARM64 collector。

## 验证

`tools/libdw_parity.py` 不执行目标架构 ELF。它检查 ELF 架构、collector 版本、`libdw.so.1`、DWARF Watch 入口和局部变量标记。

```powershell
python tools/libdw_parity.py `
  --x86-collector build-wsl-m16-dw/collector/embwave-collector `
  --arm64-collector build/collectors/linux-arm64/embwave-collector
```

正式发布还应使用发布契约的强制模式。

```powershell
python tools/release_check.py --root . `
  --x86-collector build-wsl-m16-dw/collector/embwave-collector `
  --arm64-collector build/collectors/linux-arm64/embwave-collector `
  --require-libdw
```

当前 WSL2 x86_64 构建结果为 894,776 字节，ARM64 已验证结果为 566,512 字节。两份 ELF 均为 64 位 little-endian，分别为 machine 62 和 183，均包含 `libdw.so.1`。x86_64 的 libdw 构建通过 24/24 collector CTest，其中包括 `watch_live`、`watch_launch`、`fast_watch`、`watch_symbols` 和 M15 组合故障矩阵。

## 发布门禁

- 两份 collector 均通过 `tools/libdw_parity.py`
- 两份 collector 均通过 `tools/release_check.py --require-libdw`
- 两份 collector 来自同一源码版本和同一发布版本号
- 设备运行时能找到兼容的 `libdw.so.1`
- 局部变量不可用时，桌面端显示能力错误，不能静默降级为已启用
