# exfatrim

Offline TRIM for exFAT volumes on macOS (and a Windows backend sharing the
same portable core). The OS exFAT drivers never issue discard/UNMAP for freed
clusters. This tool reads the exFAT Allocation Bitmap directly and sends
`DKIOCUNMAP` (macOS) or DSM trim (Windows) for every free cluster range.

## Usage

    make
    sudo ./exfatrim --dry-run /dev/disk5s1          # parse + report only
    sudo ./exfatrim --min-len 4M /dev/disk5s1       # skip ranges < 4 MiB
    sudo ./exfatrim /dev/disk5s1                    # unmount, trim, re-claim

`--min-len SIZE` (K/M/G/T suffix) matches Linux FITRIM semantics: the
threshold is converted with the same floor division as the kernel
(`range->minlen >> cluster_size_bits`), and a free run is kept only when its
cluster count is at least that value. Kernel reference: `fs/exfat/balloc.c`
`exfat_trim_fs()`.

The volume is unmounted through DiskArbitration and claimed so it cannot be
auto-mounted during the operation. The tool never writes filesystem metadata,
so it is safe and idempotent. It refuses dirty volumes (`fsck_exfat` first)
and devices that do not advertise UNMAP.

## Layout

- `src/exfatrim.h`, `src/exfat.c` — portable exFAT boot sector, FAT chain,
  allocation bitmap parsing, free-extent calculation and FITRIM-compatible
  min-len filtering (no OS deps).
- `src/platform.h` — backend interface.
- `src/platform_macos.c` — block device I/O, `DKIOCUNMAP` batching.
- `src/platform_macos_offline.c` — DiskArbitration unmount + claim.
- `src/platform_windows.c` — Windows `CreateFile` / DSM trim backend.
- `tests/test_exfat.c` — known-answer unit tests.
- `tests/test_image.sh` — integration test on a real exFAT disk image.

## Test

    make test

## Known limits

- Runs as root; the device must be offline (handled automatically).
- No public macOS ioctl reports UNMAP granularity; physical block size is
  used as a conservative alignment.
- TRIM is not a secure erase; reads after UNMAP are undefined.
- Gain requires a UAS bridge that passes UNMAP through (check with
  `ioreg`/`sg_vpd`); BOT-only enclosures ignore it.
