# exfatrim

English | [简体中文](README.zh-CN.md)

Fixes slow writes on SSDs formatted as exFAT.

When an SSD is formatted as exFAT (the format portable drives commonly use),
neither Windows nor macOS tells the drive which space is free when files are
deleted. After repeated write/delete cycles, writes get slower and slower —
sometimes down to a few MB/s. This tool hands that free space back to the SSD
with a single offline TRIM, restoring write speed. Works on Windows and macOS.

## Background

### Why this tool exists

I use both Windows and macOS, and I have a Samsung T9 portable SSD formatted
as exFAT. After filling and deleting the drive a few times, sustained write
speed fell to around 1.x MB/s with wild swings, while reads were completely
normal. Controlled tests ruled out the link, the controller, and filesystem
damage (details under [Real-hardware validation](#real-hardware-validation));
the drive itself was healthy.

Root cause: when files are deleted and their space is freed, the exFAT
drivers in both Windows and macOS never tell the SSD that the space is no
longer in use. exFAT was designed for removable flash media, and both drivers
treat it that way — so the SSD keeps believing those blocks still hold live
data, and has to copy and erase around them on every write, which gets slower
and slower. Linux solves this with `fstrim`, but Windows and macOS have no
equivalent support.

So I wrote this tool: it does the same job offline on both Windows and macOS,
handing all that free space back to the SSD in one go. It is verified to work
on the T9 above: sustained write speed recovered from ~1.x MB/s to normal
speed (see [Real-hardware validation](#real-hardware-validation)).

Related write-ups of the same symptoms on Samsung portable SSDs (different
causes; check firmware and controller state before assuming TRIM is the fix):

- Reddit: <https://www.reddit.com/r/WindowsHelp/comments/1rb9von/fixed_samsung_t9_and_t7_ssd_write_speed_drops_to/>
- WeChat (T7 Shield, exFAT on macOS and Windows, fixed by firmware update): <https://mp.weixin.qq.com/s/S1nJ3JjK8lzcr_G6-AZcZQ>

### What TRIM is and why it matters

Flash memory (NAND) inside an SSD has two quirks:

- It cannot be overwritten in place. To rewrite a location, the whole erase
  block must be erased first — and erase blocks are much larger than the
  pages/sectors used for reads and writes.
- Its erase cycles are limited. Each block can only be programmed/erased a
  finite number of times (P/E cycles).

To make flash behave like an ordinary disk, SSD firmware runs a manager
called the FTL (Flash Translation Layer), which translates the reads and
writes sent by the OS into actual flash operations.

The trouble comes when files are deleted: a filesystem designed for
traditional mechanical hard drives only marks that space as free in its own
records; it never tells the SSD that the data there is obsolete. The SSD keeps thinking those blocks hold live data, so every
write has to copy and erase around them — slower and slower, and more wear
on the flash.

TRIM (ATA) / UNMAP (SCSI) / Deallocate (NVMe) adds that missing
notification: "these blocks no longer hold data; reclaim them." Once
notified, the SSD can erase and reuse those blocks directly instead of moving
old data around on writes — preserving both speed and endurance.

Unfortunately, the exFAT drivers in both Windows and macOS never send this
notification — which is exactly the gap this tool fills.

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

## Usage

Download the build for your system from
[GitHub releases](https://github.com/chen3feng/exfatrim/releases):

- macOS (universal): [exfatrim-0.1.1-macos-universal.tar.gz](https://github.com/chen3feng/exfatrim/releases/download/v0.1.1/exfatrim-0.1.1-macos-universal.tar.gz)
- Windows (x64): [exfatrim-0.1.1-windows-x64.zip](https://github.com/chen3feng/exfatrim/releases/download/v0.1.1/exfatrim-0.1.1-windows-x64.zip)

### macOS

1. Use `diskutil list` to find the device for your exFAT volume
   (e.g. `/dev/disk5s1`).
2. Run with `--dry-run` first: it only parses and reports, changing nothing.
3. When it looks right, run for real: the tool unmounts the volume, performs
   the TRIM, and remounts it when done.

```sh
sudo ./exfatrim --dry-run /dev/disk5s1          # parse and report only
sudo ./exfatrim /dev/disk5s1                    # unmount, TRIM, re-mount
```

Requires `sudo`; close files and quit apps on the volume first.

### Windows

1. Find the drive letter of your exFAT volume (e.g. `I:`).
2. Run with `--dry-run` first: it only parses and reports, changing nothing.
3. When it looks right, run for real.

```bat
exfatrim.exe --dry-run I:            # parse and report only
exfatrim.exe I:                      # lock volume, TRIM
```

Run as administrator; close open files and Explorer windows on the volume
first.

### Common options and notes

- `--min-len 4M`: skip free ranges smaller than 4 MiB, e.g.
  `sudo ./exfatrim --min-len 4M /dev/disk5s1` (see Technical details below).
- The tool only reads filesystem information and never modifies files or
  directories; re-running is safe.
- It refuses to run on volumes with filesystem errors (dirty) or devices that
  do not support reclaim commands, rather than risk damage.

### Technical details

#### Platform implementation

- macOS: unmounts and claims the volume through DiskArbitration so it cannot
  be auto-mounted during the operation; sends UNMAP in batches via
  `DKIOCUNMAP` for every free cluster range.
- Windows: accepts `I:` or `\\.\I:` as the volume argument (also a volume GUID
  path); locks the volume with `FSCTL_LOCK_VOLUME` for exclusive access, reads
  the allocation bitmap through the locked volume handle, and sends DSM trim
  via `IOCTL_STORAGE_MANAGE_DATA_SET_ATTRIBUTES`.
- The tool never writes filesystem metadata, so it is safe and idempotent.
- Refuses dirty volumes (run `fsck_exfat` on macOS, `chkdsk /f` on Windows
  first) and devices that do not advertise UNMAP support.

#### `--min-len`

`--min-len SIZE` (K/M/G/T suffixes allowed) matches Linux FITRIM semantics:
the threshold is converted with the same floor division as the kernel
(`range->minlen >> cluster_size_bits`), and a free run is kept only when its
cluster count is at least that value. Kernel reference: `fs/exfat/balloc.c`
`exfat_trim_fs()`.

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

#### Failure before TRIM

The T9 (4 TB exFAT) was attached over USB 3.2 (`Device Speed = 4`,
`bcdUSB = 0x0320`). Reads were normal and stable (~814-969 MB/s), but
sequential writes collapsed and swung wildly: 4.9-24 MB/s across
512 MiB-2 GiB tests.

| Write test | Speed |
| --- | --- |
| 2 GiB | 5.7 MB/s |
| 1 GiB | 15.0 MB/s |
| 512 MiB | 6.4 MB/s |
| 1 GiB (after a Windows diagnostic pass) | 24.0 MB/s |
| 512 MiB (after a Windows diagnostic pass) | 4.86 MB/s |

#### Repair attempts did not help

- First Aid (macOS disk repair): a 1 GiB write briefly rose from 5.7 to
  15.0 MB/s, then the next 512 MiB write fell back to 6.4 MB/s.
- `chkdsk /f` on Windows: no improvement; writes stayed at 7.06-21.5 MB/s.

#### Controls

| Control | Result | Meaning |
| --- | --- | --- |
| SanDisk SSD on the same Mac port | 881 MB/s write | link healthy |
| Fresh exFAT image on the internal SSD | 1369 MB/s write | macOS exFAT driver healthy |
| Same T9 on Windows over USB 3.0, `winsat disk` | 365 MB/s read, 388 MB/s write | drive and volume data healthy, at the USB 3.0 ceiling |

With everything else ruled out, the cause was simply that the volume had
never been TRIMmed.

#### Recovery after TRIM (measured on macOS)

After the Windows-backend TRIM, write speed recovered:

| Write test | Speed |
| --- | --- |
| First 1 GiB | 25.5 MB/s (still slow) |
| 512 MiB | 899.8 MB/s |
| 1 GiB | 429.4 MB/s |
| Sustained 4 GiB | 92.3 MB/s |

Reads were ~944 MB/s.

#### macOS backend dry run

A macOS-backend `--dry-run` on the same T9 (512-byte sectors, 128 KiB
clusters, 30,522,504 clusters):

- Reported 1,785,670,270,976 bytes free in 11,364 ranges; alignment to
  512 bytes left both bytes and range count unchanged (no alignment loss).
- The OS reported 1,785,670,008,832 bytes free (44.6%), 262,144 bytes (two
  clusters) less.

## Build

On macOS, just run `make` to produce `./exfatrim`.

On Windows, build from an MSVC Developer Command Prompt (or after running
`vcvars64.bat`):

```bat
cl /nologo /W4 /WX /D_CRT_SECURE_NO_WARNINGS /Isrc ^
    src\main.c src\exfat.c src\platform_windows.c /Fe:exfatrim.exe
```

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

```sh
make test                 # unit tests + real-image integration test
make check                # clang-format, strict warnings, sh -n
make check CLANG_FORMAT=/path/to/pinned/clang-format
```

`make check` runs clang-format (18.1.8 in CI), strict compiler warnings
(`-Werror -Wshadow -Wconversion -Wsign-conversion`), and a shell syntax
check. CI (`.github/workflows/ci.yml`) runs three jobs: Linux core checks and
unit tests, macOS build plus integration test, and an MSVC build/link check of
the Windows backend.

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
