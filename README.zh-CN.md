# exfatrim | [English](README.md) | 简体中文

在 macOS 上对 exFAT 卷做离线 TRIM；Windows 后端与 macOS 共用同一份可移植
核心。Windows 和 macOS 的 exFAT 驱动都不会为释放的簇发送 discard/UNMAP。
本工具直接读取 exFAT Allocation Bitmap，对每段空闲簇区间发送
`DKIOCUNMAP`（macOS）或 DSM trim（Windows）。

## 构建与使用

    make
    sudo ./exfatrim --dry-run /dev/disk5s1          # 只解析和报告
    sudo ./exfatrim --min-len 4M /dev/disk5s1       # 跳过小于 4 MiB 的区间
    sudo ./exfatrim /dev/disk5s1                    # 卸载、TRIM、恢复占用

`--min-len SIZE`（支持 K/M/G/T 后缀）对齐 Linux FITRIM 语义：阈值的换算与
内核一致，按簇向下取整（`range->minlen >> cluster_size_bits`）；只有簇数
不少于该值的空闲区间才保留。内核参考：`fs/exfat/balloc.c` 的
`exfat_trim_fs()`。

工具通过 DiskArbitration 卸载卷并 claim，操作期间不会被自动重挂。工具不写
任何文件系统元数据，因此安全且幂等。遇到 dirty 卷（先运行 `fsck_exfat`）
或未声明 UNMAP 的设备会拒绝执行。

## 目录结构

- `src/exfatrim.h`、`src/exfat.c` — 可移植的 exFAT 引导扇区、FAT 链、
  Allocation Bitmap 解析、空闲区间计算，以及兼容 FITRIM 的 min-len 过滤
  （不依赖操作系统）。
- `src/platform.h` — 平台后端接口。
- `src/platform_macos.c` — 块设备读写与 `DKIOCUNMAP` 批处理。
- `src/platform_macos_offline.c` — 通过 DiskArbitration 卸载并 claim。
- `src/platform_windows.c` — Windows `CreateFile` / DSM trim 后端。
- `tests/test_exfat.c` — 已知答案单元测试。
- `tests/test_image.sh` — 真实 exFAT 磁盘镜像上的集成测试。

## 测试与检查

    make test                 # 单元测试 + 真实镜像集成测试
    make check                # clang-format、严格警告、sh -n
    make check CLANG_FORMAT=/path/to/pinned/clang-format

`make check` 运行 clang-format（CI 固定 18.1.8）、严格编译警告
（`-Werror -Wshadow -Wconversion -Wsign-conversion`）和 shell 语法检查。
CI（`.github/workflows/ci.yml`）包含三个任务：Linux 核心检查与单元测试、
macOS 构建与集成测试、Windows 后端的 MSVC 编译检查。

## 已知限制

- 需要 root 运行；设备须处于离线状态（工具会自动处理）。
- macOS 没有公开的 ioctl 返回 UNMAP 粒度；工具保守地使用物理块大小作为
  对齐粒度。
- TRIM 不是安全擦除；UNMAP 后的读取行为未定义。
- 需要支持 UNMAP 透传的 UAS 桥接（用 `ioreg`/`sg_vpd` 确认）；仅 BOT 的
  硬盘盒会忽略该指令。
- Windows 后端目前只做了编译检查，尚未在 Windows 实机上运行。
