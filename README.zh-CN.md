# exfatrim

[English](README.md) | 简体中文

在 macOS 上对 exFAT 卷做离线 TRIM；Windows 后端与 macOS 共用同一份可移植
核心。本工具直接读取 exFAT Allocation Bitmap，对每段空闲簇区间发送
`DKIOCUNMAP`（macOS）或 DSM trim（Windows）。

## 背景

### TRIM 是什么，为什么重要

SSD 基于 NAND 闪存。NAND 有两个硬伤，直接暴露给操作系统会非常难用：

- 不能原地覆盖写：写前必须先擦除；擦除单位是块（Block），读写单位是页
  （Page）/ 扇区（Sector），比块小得多。
- 寿命有限：每个块能承受的编程/擦除次数（P/E Cycle）有上限。

FTL（Flash Translation Layer，闪存转换层）是 SSD、eMMC、UFS 等 NAND 闪存
设备固件里的“大管家”，负责把主机发来的逻辑地址读写转换成闪存芯片能执行
的物理操作，让闪存用起来像传统块设备。

因此，文件系统删除文件后如果从不告诉 SSD 哪些块已经空闲，FTL 会一直以为
这些块还存着有效数据。每次写入都要做更多搬移和擦除，既消耗 P/E 次数，又
让持续写入速度崩溃。TRIM（ATA）/ UNMAP（SCSI）/ Deallocate（NVMe）就是告
诉 SSD“这些块不再有数据，可以回收”的命令。

TRIM 对这两个硬伤的缓解：

- 不能原地覆盖写：块被标记为空闲后，FTL 可以直接擦除并复用，不必先把
  旧页搬去新块。写入时的搬移和写放大减少，速度得以保持。
- 寿命有限：擦除并复用主机已经不要的块，省掉了为搬运无效数据而额外消耗
  的编程/擦除次数。

Windows 和 macOS 的 exFAT 驱动都不会为释放的簇发送 discard/UNMAP。
exFAT 面向可移动闪存设计，两边的驱动都按这个定位处理。格式化为 exFAT 的
USB SSD 上，空闲空间永远不会归还给设备。

### 为什么做这个工具

本工具源于在格式化为 exFAT 的三星 T9 移动 SSD 上遇到的实际问题：反复写满
再删除几次之后，写入速度掉到了 1.x MB/s。盘本身是好的，只是 FTL 从未被告知
哪些块已经空闲。Linux 上用 `fstrim` 可以解决，它会调用 exFAT 驱动的
`exfat_trim_fs()`；Windows 和 macOS 没有对应的 exFAT 支持。

本工具离线完成同样的工作：卸载卷，直接读取 exFAT Allocation Bitmap，对每
段空闲簇区间发送 UNMAP。

随后在 Windows 上构建并针对处于该状态的三星 T9 4 TB exFAT 盘运行了该后端，
在 USB 2.0 链路上将持续写入速度从约 1.x MB/s 恢复到约 32 MB/s；详细数据见
下文“实机验证”一节。

同样现象的相关记录（成因不尽相同；先排除固件和控制器问题，再判断是否是
TRIM 问题）：

- Reddit：<https://www.reddit.com/r/WindowsHelp/comments/1rb9von/fixed_samsung_t9_and_t7_ssd_write_speed_drops_to/>
- 微信公众号（T7 Shield，exFAT 用于 macOS 与 Windows，最终由固件升级修复）：<https://mp.weixin.qq.com/s/S1nJ3JjK8lzcr_G6-AZcZQ>

## 免责声明

本工具会直接对块设备进行底层读写，并向卷所在的底层设备发送 TRIM/UNMAP
指令。尽管工具只读取 exFAT 元数据、不写入文件系统结构，但程序缺陷、固件或
驱动问题、选错设备、断电等中断情况仍可能导致数据丢失或损坏。**请先备份重要
数据；在用于真实数据前，先用 `--dry-run` 并在非关键磁盘或镜像上测试；使用
本工具的风险完全由使用者自行承担。在法律允许的最大范围内，作者不提供任何
担保，也不对数据丢失、设备损坏或任何其他后果承担责任。**

## 构建与使用

预编译产物见
[GitHub Releases](https://github.com/chen3feng/exfatrim/releases)：

- macOS（通用二进制）：[exfatrim-0.1-macos-universal.tar.gz](https://github.com/chen3feng/exfatrim/releases/download/v0.1/exfatrim-0.1-macos-universal.tar.gz)
- Windows（x64）：[exfatrim-0.1-windows-x64.zip](https://github.com/chen3feng/exfatrim/releases/download/v0.1/exfatrim-0.1-windows-x64.zip)

    make
    sudo ./exfatrim --dry-run /dev/disk5s1          # 只解析和报告
    sudo ./exfatrim --min-len 4M /dev/disk5s1       # 跳过小于 4 MiB 的区间
    sudo ./exfatrim /dev/disk5s1                    # 卸载、TRIM、恢复占用

Windows 上在 MSVC 开发者命令提示符（或先运行 `vcvars64.bat`）中构建，
并以管理员身份运行：

    cl /nologo /W4 /WX /D_CRT_SECURE_NO_WARNINGS /Isrc ^
        src\main.c src\exfat.c src\platform_windows.c /Fe:exfatrim.exe
    exfatrim.exe --dry-run I:
    exfatrim.exe I:

Windows 接受 `I:` 或 `\\.\I:`（也支持卷 GUID 路径）。工具在运行期间用
`FSCTL_LOCK_VOLUME` 锁定卷，因此运行前请关闭该卷上打开的文件和资源管理器
窗口。随后通过锁定的卷句柄读取 Allocation Bitmap，并用
`IOCTL_STORAGE_MANAGE_DATA_SET_ATTRIBUTES` 发送 DSM trim。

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
- `src/platform_windows.c` — Windows `CreateFile` / 卷锁定 / DSM trim 后端。
- `tests/test_exfat.c` — 已知答案单元测试。
- `tests/test_image.sh` — 真实 exFAT 磁盘镜像上的集成测试。

## 测试与检查

    make test                 # 单元测试 + 真实镜像集成测试
    make check                # clang-format、严格警告、sh -n
    make check CLANG_FORMAT=/path/to/pinned/clang-format

`make check` 运行 clang-format（CI 固定 18.1.8）、严格编译警告
（`-Werror -Wshadow -Wconversion -Wsign-conversion`）和 shell 语法检查。
CI（`.github/workflows/ci.yml`）包含三个任务：Linux 核心检查与单元测试、
macOS 构建与集成测试、Windows 后端的 MSVC 构建/链接检查。

## 实机验证

Windows 后端使用 MSVC 构建，并在格式化为 exFAT 的三星 PSSD T9 4 TB 上
运行（512 字节逻辑扇区、128 KiB 簇、30,522,504 个簇）：

- dry-run：计算出的空闲空间与操作系统报告一致
  （1,793,340,735,488 字节，共 11,541 段）。
- TRIM：通过 462 次 DSM IOCTL（约 82 秒）发送了 11,541 段、共
  1,793,340,735,488 字节，全部成功。卷保持挂载、干净且可访问，空闲空间
  不变。
- 性能：TRIM 前持续写入速度已降至约 1.x MB/s；TRIM 后，1 GiB 顺序
  `WriteThrough` 测试稳定在约 32.15 MB/s，测试期间未出现复位或掉盘；
  读取速度约 33.8 MB/s。本次测试时设备协商为 USB 2.0 High Speed，因此
  约 32-34 MB/s 是 USB 2.0 链路上限，而非 SSD 本身的上限。

### macOS 后端与 TRIM 后 USB 3.2 实测

macOS 后端用 `make` 构建，单元测试与磁盘镜像集成测试全部通过
（`make test`）。本次 T9 的 TRIM 是用 Windows 后端执行的（Windows 那台机器
只能通过 USB 2.0 测试，见上文）。

TRIM 前在本机上观察到的故障：T9（4 TB exFAT）通过 USB 3.2 链路连接
（`Device Speed = 4`、`bcdUSB = 0x0320`），读取正常且稳定（约
814-969 MB/s），但顺序写入崩溃且大幅抖动：512 MiB-2 GiB 测试在
4.9-24 MB/s 之间（例如 2 GiB 5.7 MB/s、1 GiB 15.0 MB/s、512 MiB
6.4 MB/s；在 Windows 上做过一轮诊断后 1 GiB 为 24.0 MB/s、512 MiB
4.86 MB/s）。macOS 的「急救」（First Aid）只让 1 GiB 写入从 5.7 MB/s
短暂升到 15.0 MB/s，下一次 512 MiB 写入又掉回 6.4 MB/s；在 Windows 上
运行 `chkdsk /f` 也没有改善（写入仍在 7.06-21.5 MB/s）。对照实验排除了
其他因素：同一 Mac 口上的 SanDisk SSD 写入 881 MB/s；内置盘上新建的
exFAT 镜像写入 1369 MB/s（macOS 的 exFAT 驱动正常）；同一块 T9 在
Windows 上通过 USB 3.0 运行 `winsat disk` 测得读取 365 MB/s、写入
388 MB/s（盘和卷数据都正常，已到 USB 3.0 上限）。原因只是这个卷从未
被 TRIM 过。

用 Windows 后端 TRIM 后，在 macOS 上测得的写入恢复：第一次 1 GiB 写入
仍较慢（25.5 MB/s），随后 512 MiB 达到 899.8 MB/s、1 GiB 429.4 MB/s，
4 GiB 持续写入 92.3 MB/s；读取约 944 MB/s。

同一块 T9（512 字节扇区、128 KiB 簇、30,522,504 个簇）上用 macOS 后端
执行 `--dry-run`，报告空闲空间 1,785,670,270,976 字节、共 11,364 段；
按 512 字节对齐后字节数与段数均不变（无对齐损失）。操作系统报告的空闲
空间为 1,785,670,008,832 字节（44.6%），少 262,144 字节（两个簇）。

## 已知限制

- 需要 root 运行；设备须处于离线状态（工具会自动处理）。
- macOS 没有公开的 ioctl 返回 UNMAP 粒度；工具保守地使用物理块大小作为
  对齐粒度。
- TRIM 不是安全擦除；UNMAP 后的读取行为未定义。
- 需要支持 UNMAP 透传的 UAS 桥接（用 `ioreg`/`sg_vpd` 确认）；仅 BOT 的
  硬盘盒会忽略该指令。
- Windows 后端需要管理员权限，且卷必须空闲（没有打开的文件）。它通过锁定
  卷而不是卸载卷来保证独占访问，并要求设备通过 `StorageDeviceTrimProperty`
  报告支持 trim。
