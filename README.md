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

On Windows the backend was built and run against a Samsung T9 4 TB exFAT
drive in this state, restoring sustained write speed from ~1.x MB/s to
~32 MB/s on a USB 2.0 link; see
[Real-hardware validation](#real-hardware-validation) for details.

Related write-ups of the same symptoms on Samsung portable SSDs (different
causes; check firmware and controller state before assuming TRIM is the fix):

- Reddit: <https://www.reddit.com/r/WindowsHelp/comments/1rb9von/fixed_samsung_t9_and_t7_ssd_write_speed_drops_to/>
- WeChat (T7 Shield, exFAT on macOS and Windows, fixed by firmware update): <https://mp.weixin.qq.com/s/S1nJ3JjK8lzcr_G6-AZcZQ>

## Disclaimer

This tool performs low-level block-device I/O and sends TRIM/UNMAP commands
directly to the device backing the volume. Although it only reads exFAT
metadata and does not write filesystem structures, bugs, firmware or driver
issues, selecting the wrong device, or interruptions such as power loss can
still cause data loss or corruption. **Back up important data first. Test
with `--dry-run` and on a non-critical disk or image before using it on real
data. Use this tool entirely at your own risk; to the maximum extent permitted
by law, the authors provide no warranty and accept no liability for data loss,
device damage, or any other consequences.**

## Build and use

Prebuilt binaries are attached to
[GitHub releases](https://github.com/chen3feng/exfatrim/releases):

- macOS (universal): [exfatrim-0.1-macos-universal.tar.gz](https://github.com/chen3feng/exfatrim/releases/download/v0.1/exfatrim-0.1-macos-universal.tar.gz)
- Windows (x64): [exfatrim-0.1-windows-x64.zip](https://github.com/chen3feng/exfatrim/releases/download/v0.1/exfatrim-0.1-windows-x64.zip)

    make
    sudo ./exfatrim --dry-run /dev/disk5s1          # parse and report only
    sudo ./exfatrim --min-len 4M /dev/disk5s1       # skip ranges < 4 MiB
    sudo ./exfatrim /dev/disk5s1                    # unmount, TRIM, re-claim

On Windows, build with MSVC from a Developer Command Prompt (or after
`vcvars64.bat`) and run elevated:

    cl /nologo /W4 /WX /D_CRT_SECURE_NO_WARNINGS /Isrc ^
        src\main.c src\exfat.c src\platform_windows.c /Fe:exfatrim.exe
    exfatrim.exe --dry-run I:
    exfatrim.exe I:

Windows accepts `I:` or `\\.\I:` (also a volume GUID path). It locks the
volume with `FSCTL_LOCK_VOLUME` for the duration of the operation, so close
open files and Explorer windows on the volume first. It then reads the
allocation bitmap through the locked volume handle and sends DSM trim via
`IOCTL_STORAGE_MANAGE_DATA_SET_ATTRIBUTES`.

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
- `src/platform_windows.c` — Windows `CreateFile` / volume lock / DSM trim
  backend.
- `tests/test_exfat.c` — known-answer unit tests.
- `tests/test_image.sh` — integration test on a real exFAT disk image.

## Test and checks

    make test                 # unit tests + real-image integration test
    make check                # clang-format, strict warnings, sh -n
    make check CLANG_FORMAT=/path/to/pinned/clang-format

`make check` runs clang-format (18.1.8 in CI), strict compiler warnings
(`-Werror -Wshadow -Wconversion -Wsign-conversion`), and a shell syntax
check. CI (`.github/workflows/ci.yml`) runs three jobs: Linux core checks and
unit tests, macOS build plus integration test, and an MSVC build/link check of
the Windows backend.

## Real-hardware validation

The Windows backend was built with MSVC and run against a Samsung PSSD T9
4 TB formatted as exFAT (512-byte logical sectors, 128 KiB clusters,
30,522,504 clusters):

- Dry run: the computed free space matched the OS-reported free space
  (1,793,340,735,488 bytes in 11,541 ranges).
- TRIM: 1,793,340,735,488 bytes across 11,541 ranges were sent in 462 DSM
  IOCTLs (about 82 s); every batch succeeded. The volume remained mounted,
  clean, and accessible, and free space was unchanged.
- Performance: sustained write speed had fallen to ~1.x MB/s before TRIM.
  After TRIM, a 1 GiB sequential `WriteThrough` test sustained ~32.15 MB/s
  with no reset or disconnect events during the test; read speed was
  ~33.8 MB/s. The drive was negotiated at USB 2.0 High Speed during this
  test, so ~32-34 MB/s is the USB 2.0 link ceiling, not the SSD limit.

### macOS backend and post-TRIM USB 3.2 measurements

The macOS backend was built with `make`, and both the unit tests and the
disk-image integration test pass (`make test`). The TRIM on this T9 was
executed with the Windows backend (the Windows machine could only test it
over USB 2.0; see above).

The failure seen on this Mac before TRIM: the T9 (4 TB exFAT) was attached
over USB 3.2 (`Device Speed = 4`, `bcdUSB = 0x0320`). Reads were normal
and stable (~814-969 MB/s), but sequential writes collapsed and swung
wildly: 4.9-24 MB/s across 512 MiB-2 GiB tests (e.g. 2 GiB 5.7 MB/s,
1 GiB 15.0 MB/s, 512 MiB 6.4 MB/s; after a Windows diagnostic pass, 1 GiB
24.0 MB/s and 512 MiB 4.86 MB/s). First Aid (macOS disk repair) only
briefly raised a 1 GiB write from 5.7 to 15.0 MB/s before the next 512 MiB
write fell back to 6.4 MB/s; `chkdsk /f` on Windows did not help either
(writes stayed at 7.06-21.5 MB/s). Controls ruled out everything else: a
SanDisk SSD on the same Mac port wrote at 881 MB/s, a fresh exFAT image on
the internal SSD wrote at 1369 MB/s (macOS exFAT driver healthy), and
`winsat disk` on Windows over USB 3.0 measured 365 MB/s read and 388 MB/s
write on the same T9 (drive and volume data healthy, at the USB 3.0
ceiling). The volume had simply never been TRIMmed.

After the Windows-backend TRIM, writes measured on macOS recovered: the
first 1 GiB write was still slow (25.5 MB/s), then 512 MiB reached
899.8 MB/s, 1 GiB 429.4 MB/s, and a sustained 4 GiB write 92.3 MB/s;
reads were ~944 MB/s.

A macOS-backend `--dry-run` on the same T9 (512-byte sectors, 128 KiB
clusters, 30,522,504 clusters) reported 1,785,670,270,976 bytes free in
11,364 ranges; alignment to 512 bytes left both bytes and range count
unchanged (no alignment loss). The OS reported 1,785,670,008,832 bytes
free (44.6%), 262,144 bytes (two clusters) less.

## Known limits

- Runs as root; the device must be offline (handled automatically).
- No public macOS ioctl reports UNMAP granularity; the physical block size
  is used as a conservative alignment.
- TRIM is not a secure erase; reads after UNMAP are undefined.
- Gain requires a UAS bridge that passes UNMAP through (check with
  `ioreg`/`sg_vpd`); BOT-only enclosures ignore it.
- The Windows backend requires an elevated process and an idle volume (no
  open files). It locks the volume instead of dismounting it, and requires a
  device that reports trim support through `StorageDeviceTrimProperty`.
