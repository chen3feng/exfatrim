# exfatrim

[English](README.md) | 简体中文

修复 exFAT 格式 SSD 写入掉速的问题。

把一块 SSD 格式化为 exFAT（移动硬盘常见的格式）后，Windows 和 macOS 在删除
文件时都不会通知 SSD 哪些空间已经空闲。反复读写之后，SSD 写入会越来越慢，甚至
掉到几 MB/s。本工具通过一次离线的 TRIM，把这些空闲空间交还给 SSD，让写入速度
恢复。支持 Windows 和 macOS。

## 背景

### 为什么做这个工具

我同时使用 Windows 和 macOS，手里有一块格式化为 exFAT 的三星 T9 移动 SSD。
反复写满再删除几次之后，持续写入速度掉到了 1.x MB/s，且大幅抖动；读取则完全
正常。对照实验排除了接口链路、控制器和文件系统损坏的可能（详见下文“实机验证”），
盘本身是好的。

原因查明：Windows 和 macOS 的 exFAT 驱动在删除文件、释放空间时，都不会通知
SSD 这些空间已经不再使用。exFAT 本是为可移动闪存设计的，两边的驱动都按这个
定位处理，于是 SSD 一直以为那些空间还存着有效数据，写入时不得不反复搬移和
擦除，速度越来越慢。Linux 上用 `fstrim` 可以解决这个问题，但 Windows 和
macOS 没有对应的支持。

于是自己写了这个工具：它能在 Windows 和 macOS 上离线完成同样的工作，把这些
空闲空间一次性交还给 SSD。已在上面这块 T9 上实测有效，持续写入从约 1.x MB/s
恢复到正常速度（详见“实机验证”）。

同样现象的相关记录（成因不尽相同；先排除固件和控制器问题，再判断是否是
TRIM 问题）：

- Reddit：<https://www.reddit.com/r/WindowsHelp/comments/1rb9von/fixed_samsung_t9_and_t7_ssd_write_speed_drops_to/>
- 微信公众号（T7 Shield，exFAT 用于 macOS 与 Windows，最终由固件升级修复）：<https://mp.weixin.qq.com/s/S1nJ3JjK8lzcr_G6-AZcZQ>

### TRIM 是什么，为什么重要

SSD 内部的闪存（NAND）有两个特点：

- 不能直接覆盖写：要改写某个位置，必须先擦除；而擦除的单位（块）比读写的
  单位（页/扇区）大得多。
- 擦写次数有限：每个块能承受的编程/擦除次数（P/E Cycle）有上限。

为了让闪存用起来像普通硬盘，SSD 固件里有一个“大管家”——FTL（Flash
Translation Layer，闪存转换层），负责把系统发来的读写请求翻译成实际的闪存
操作。

问题出在删除文件的时候：针对传统机械硬盘设计的文件系统只是在自己的记录里把这些
空间标记为空闲，并不会通知 SSD 这些数据已经作废。SSD 一直以为那些位置还存着有效数据，写入新数据
时只好不断搬移和擦除，既拖慢速度，又浪费擦写寿命。

TRIM（ATA）/ UNMAP（SCSI）/ Deallocate（NVMe）就是补上这一步通知：告诉
SSD“这些块已经没用了，可以回收”。收到通知后，SSD 可以直接擦除并复用这些块，
写入时不必再搬移旧数据，速度和寿命都能保住。

遗憾的是，Windows 和 macOS 的 exFAT 驱动都不会发送这一通知，这也是本工具要
解决的问题。

## 免责声明

本工具会直接对块设备进行底层读写，并向卷所在的底层设备发送 TRIM/UNMAP
指令。尽管工具只读取 exFAT 元数据、不写入文件系统结构，但程序缺陷、固件或
驱动问题、选错设备、断电等中断情况仍可能导致数据丢失或损坏。**请先备份重要
数据；在用于真实数据前，先用 `--dry-run` 并在非关键磁盘或镜像上测试；使用
本工具的风险完全由使用者自行承担。在法律允许的最大范围内，作者不提供任何
担保，也不对数据丢失、设备损坏或任何其他后果承担责任。**

## 使用

从 [GitHub Releases](https://github.com/chen3feng/exfatrim/releases) 下载
对应系统的版本：

- macOS（通用二进制）：[exfatrim-0.1.1-macos-universal.tar.gz](https://github.com/chen3feng/exfatrim/releases/download/v0.1.1/exfatrim-0.1.1-macos-universal.tar.gz)
- Windows（x64）：[exfatrim-0.1.1-windows-x64.zip](https://github.com/chen3feng/exfatrim/releases/download/v0.1.1/exfatrim-0.1.1-windows-x64.zip)

### macOS

1. 用 `diskutil list` 找到要处理的 exFAT 卷对应的设备（如 `/dev/disk5s1`）。
2. 先用 `--dry-run` 预览：只解析和报告，不改动任何数据。
3. 确认无误后正式运行：工具会自动卸载卷、执行 TRIM，完成后恢复挂载。

```sh
sudo ./exfatrim --dry-run /dev/disk5s1          # 只解析和报告
sudo ./exfatrim /dev/disk5s1                    # 卸载、TRIM、恢复挂载
```

需要 `sudo` 权限；运行前建议先关闭该卷上打开的文件和程序。

### Windows

1. 确认 exFAT 卷的盘符（如 `I:`）。
2. 先用 `--dry-run` 预览：只解析和报告，不改动任何数据。
3. 确认无误后正式运行。

```bat
exfatrim.exe --dry-run I:            # 只解析和报告
exfatrim.exe I:                      # 锁定卷、TRIM
```

需要以管理员身份运行；运行前请关闭该卷上打开的文件和资源管理器窗口。

### 通用选项和注意事项

- `--min-len 4M`：跳过小于 4 MiB 的空闲区间，例如
  `sudo ./exfatrim --min-len 4M /dev/disk5s1`（原理见下文技术细节）。
- 工具只读取文件系统信息，不修改任何文件或目录，重复运行是安全的。
- 遇到文件系统有错误的卷（dirty）或设备不支持回收指令时会拒绝执行，不会
  冒险操作。

### 技术细节

#### 平台实现

- macOS：通过 DiskArbitration 卸载卷并 claim，操作期间不会被自动重挂；对每段
  空闲簇区间调用 `DKIOCUNMAP` 批量发送 UNMAP。
- Windows：卷参数接受 `I:` 或 `\\.\I:`（也支持卷 GUID 路径）；运行期间用
  `FSCTL_LOCK_VOLUME` 锁定卷以保证独占访问，通过锁定的卷句柄读取 Allocation
  Bitmap，再用 `IOCTL_STORAGE_MANAGE_DATA_SET_ATTRIBUTES` 发送 DSM trim。
- 工具不写任何文件系统元数据，因此安全且幂等。
- 遇到 dirty 卷（macOS 先运行 `fsck_exfat`，Windows 先运行 `chkdsk /f`）或
  未声明支持 UNMAP 的设备会拒绝执行。

#### `--min-len`

`--min-len SIZE`（支持 K/M/G/T 后缀）对齐 Linux FITRIM 语义：阈值的换算与
内核一致，按簇向下取整（`range->minlen >> cluster_size_bits`）；只有簇数不少于
该值的空闲区间才保留。内核参考：`fs/exfat/balloc.c` 的 `exfat_trim_fs()`。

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

#### TRIM 前的故障

T9（4 TB exFAT）通过 USB 3.2 链路连接（`Device Speed = 4`、
`bcdUSB = 0x0320`）。读取正常且稳定（约 814-969 MB/s），但顺序写入崩溃且
大幅抖动，512 MiB-2 GiB 测试在 4.9-24 MB/s 之间：

| 写入测试 | 速度 |
| --- | --- |
| 2 GiB | 5.7 MB/s |
| 1 GiB | 15.0 MB/s |
| 512 MiB | 6.4 MB/s |
| 1 GiB（Windows 上诊断一轮后） | 24.0 MB/s |
| 512 MiB（Windows 上诊断一轮后） | 4.86 MB/s |

#### 修复尝试无效

- macOS「急救」（First Aid）：1 GiB 写入从 5.7 MB/s 短暂升到 15.0 MB/s，
  下一次 512 MiB 写入又掉回 6.4 MB/s。
- Windows `chkdsk /f`：没有改善，写入仍在 7.06-21.5 MB/s。

#### 对照实验

| 对照项 | 结果 | 说明 |
| --- | --- | --- |
| 同一 Mac 口上的 SanDisk SSD | 写入 881 MB/s | 链路正常 |
| 内置盘上新建的 exFAT 镜像 | 写入 1369 MB/s | macOS exFAT 驱动正常 |
| 同一块 T9，Windows USB 3.0 运行 `winsat disk` | 读 365 / 写 388 MB/s | 盘和卷数据正常，已到 USB 3.0 上限 |

排除了其他因素，原因只是这个卷从未被 TRIM 过。

#### TRIM 后恢复（macOS 上测得）

用 Windows 后端 TRIM 后，写入速度恢复：

| 写入测试 | 速度 |
| --- | --- |
| 第一次 1 GiB | 25.5 MB/s（仍较慢） |
| 512 MiB | 899.8 MB/s |
| 1 GiB | 429.4 MB/s |
| 4 GiB 持续写入 | 92.3 MB/s |

读取约 944 MB/s。

#### macOS 后端 dry-run

同一块 T9（512 字节扇区、128 KiB 簇、30,522,504 个簇）上用 macOS 后端执行
`--dry-run`：

- 工具报告空闲空间 1,785,670,270,976 字节，共 11,364 段；按 512 字节对齐后
  字节数与段数均不变（无对齐损失）。
- 操作系统报告空闲空间 1,785,670,008,832 字节（44.6%），比工具少
  262,144 字节（两个簇）。

## 构建

macOS 上直接运行 `make` 生成 `./exfatrim`。

Windows 上在 MSVC 开发者命令提示符（或先运行 `vcvars64.bat`）中构建：

```bat
cl /nologo /W4 /WX /D_CRT_SECURE_NO_WARNINGS /Isrc ^
    src\main.c src\exfat.c src\platform_windows.c /Fe:exfatrim.exe
```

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

```sh
make test                 # 单元测试 + 真实镜像集成测试
make check                # clang-format、严格警告、sh -n
make check CLANG_FORMAT=/path/to/pinned/clang-format
```

`make check` 运行 clang-format（CI 固定 18.1.8）、严格编译警告
（`-Werror -Wshadow -Wconversion -Wsign-conversion`）和 shell 语法检查。
CI（`.github/workflows/ci.yml`）包含三个任务：Linux 核心检查与单元测试、
macOS 构建与集成测试、Windows 后端的 MSVC 构建/链接检查。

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
