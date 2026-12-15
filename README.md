# exfatrim

English | [简体中文](README.zh-CN.md)

Offline TRIM for exFAT volumes on macOS, with a Windows backend that shares
the same portable core. This tool reads the exFAT Allocation Bitmap directly
and sends `DKIOCUNMAP` (macOS) or DSM trim (Windows) for every free cluster
range.

## Background

### What TRIM is and why it matters

SSDs are built on NAND flash. Two properties make raw flash hard for an OS
to use directly:

- No in-place overwrite. A block must be erased before it is written again,
  while reads and writes happen in pages or sectors, which are much smaller
  than an erase block.
- Limited endurance. Each block tolerates only a finite number of
  program/erase (P/E) cycles.

An FTL (Flash Translation Layer) is the controller firmware in SSDs, eMMC
and UFS devices that translates host logical reads and writes into physical
flash operations, so the flash looks like a conventional block device.

Because of this, a filesystem that deletes a file but never tells the SSD
which blocks are free leaves the FTL thinking those blocks still hold live
data. Every write then needs more copying and erasing, which burns P/E
cycles and collapses sustained write speed. TRIM (ATA) / UNMAP (SCSI) /
Deallocate (NVMe) is the command that tells the drive "these blocks no
longer hold data; reclaim them."

TRIM eases both limits:

- No in-place overwrite: with blocks marked free, the FTL can erase them
  and use them directly instead of copying stale pages to a new block first.
  Write work and write amplification drop, so speed holds.
- Limited endurance: erasing and reusing blocks the host no longer cares
  about avoids extra program/erase cycles spent moving dead data around.

The exFAT drivers in both Windows and macOS never issue discard/UNMAP for
freed clusters. exFAT was designed for removable flash media, and both
drivers treat it that way. On an exFAT-formatted USB SSD, free space is never
returned to the drive.

### The problem this tool solves

This tool was written after hitting the problem on a Samsung T9 portable SSD
formatted as exFAT. After filling and deleting the drive a few times, write
speed dropped to around 1.x MB/s. The drive was healthy; the FTL had simply
never been told which blocks were free.
On Linux this is fixed by `fstrim`, which calls the exFAT driver's
`exfat_trim_fs()`. Windows and macOS have no equivalent for exFAT.

This tool does the same job offline: unmount the volume, read the exFAT
Allocation Bitmap directly, and send UNMAP for every free cluster range.

Related write-ups of the same symptoms on Samsung portable SSDs (different
causes; check firmware and controller state before assuming TRIM is the fix):
- Reddit: <https://www.reddit.com/r/WindowsHelp/comments/1rb9von/fixed_samsung_t9_and_t7_ssd_write_speed_drops_to/>
- WeChat (T7 Shield, exFAT on macOS and Windows, fixed by firmware update): <https://mp.weixin.qq.com/s/S1nJ3JjK8lzcr_G6-AZcZQ>

## Build and use

    make
    sudo ./exfatrim --dry-run /dev/disk5s1          # parse and report only
    sudo ./exfatrim --min-len 4M /dev/disk5s1       # skip ranges < 4 MiB
    sudo ./exfatrim /dev/disk5s1                    # unmount, trim, re-claim

`--min-len SIZE` (K/M/G/T suffixes allowed) matches Linux FITRIM semantics:
the threshold is converted with the same floor division as the kernel
(`range->minlen >> cluster_size_bits`), and a free run is kept only when its
cluster count is at least that value. Kernel reference: `fs/exfat/balloc.c`
`exfat_trim_fs()`.

The volume is unmounted through DiskArbitration and claimed so it cannot be
auto-mounted during the operation. The tool never writes filesystem
metadata, so it is safe and idempotent. It refuses dirty volumes (run
`fsck_exfat` first) and devices that do not advertise UNMAP.

## Layout

- `src/exfatrim.h`, `src/exfat.c` — portable exFAT boot sector, FAT chain,
  allocation bitmap parsing, free-extent calculation and FITRIM-compatible
  min-len filtering (no OS dependencies).
- `src/platform.h` — backend interface.
- `src/platform_macos.c` — block device I/O and `DKIOCUNMAP` batching.
- `src/platform_macos_offline.c` — DiskArbitration unmount and claim.
- `src/platform_windows.c` — Windows `CreateFile` / DSM trim backend.
- `tests/test_exfat.c` — known-answer unit tests.
- `tests/test_image.sh` — integration test on a real exFAT disk image.

## Test and checks

    make test                 # unit tests + real-image integration test
    make check                # clang-format, strict warnings, sh -n
    make check CLANG_FORMAT=/path/to/pinned/clang-format

`make check` runs clang-format (18.1.8 in CI), strict compiler warnings
(`-Werror -Wshadow -Wconversion -Wsign-conversion`), and a shell syntax
check. CI (`.github/workflows/ci.yml`) runs three jobs: Linux core checks and
unit tests, macOS build plus integration test, and an MSVC compile check of
the Windows backend.

## Known limits

- Runs as root; the device must be offline (handled automatically).
- No public macOS ioctl reports UNMAP granularity; the physical block size
  is used as a conservative alignment.
- TRIM is not a secure erase; reads after UNMAP are undefined.
- Gain requires a UAS bridge that passes UNMAP through (check with
  `ioreg`/`sg_vpd`); BOT-only enclosures ignore it.
- The Windows backend is compile-checked only; it has not been run on
  Windows hardware.
