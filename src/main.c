/* exfatrim: offline TRIM for exFAT volumes by walking the allocation bitmap.
 *
 * Usage: exfatrim [--dry-run] [--min-len SIZE] <device>
 *   (e.g. /dev/disk5s1, /dev/rdisk5s1 or I:)
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "exfatrim.h"
#include "platform.h"

#ifndef EXFATRIM_VERSION
#define EXFATRIM_VERSION "0.1.1"
#endif

static int dev_read_cb(void *ctx, uint64_t offset, void *buf, size_t len) {
    return exdev_read((exdev_t *)ctx, offset, buf, len);
}

static void usage(const char *argv0) {
    fprintf(stderr,
            "usage: %s [--dry-run] [--min-len SIZE] <exfat-device-node>\n"
            "  Locks/unmounts the volume, reads the exFAT allocation bitmap\n"
            "  and sends TRIM (UNMAP) for every free cluster range.\n"
            "  --dry-run        parse and report only; do not issue UNMAP.\n"
            "  --min-len SIZE   skip free ranges shorter than SIZE (K/M/G\n"
            "                   suffixes allowed). Matches Linux FITRIM: the\n"
            "                   threshold is rounded down to whole clusters.\n"
            "  --version        print version and exit.\n",
            argv0);
}

/* Parse a byte size with optional K/M/G suffix. Returns 0 on success. */
static int parse_size(const char *s, uint64_t *out) {
    if (!s || !*s || *s == '-')
        return -1;
    char *end = NULL;
    errno = 0;
    unsigned long long v = strtoull(s, &end, 10);
    if (errno || end == s)
        return -1;
    uint64_t mult = 1;
    if (*end) {
        switch (*end) {
        case 'k':
        case 'K':
            mult = 1024ULL;
            break;
        case 'm':
        case 'M':
            mult = 1024ULL * 1024;
            break;
        case 'g':
        case 'G':
            mult = 1024ULL * 1024 * 1024;
            break;
        case 't':
        case 'T':
            mult = 1024ULL * 1024 * 1024 * 1024;
            break;
        default:
            return -1;
        }
        end++;
    }
    if (*end)
        return -1;
    if (v > UINT64_MAX / mult)
        return -1;
    *out = (uint64_t)v * mult;
    return 0;
}

int main(int argc, char **argv) {
    int dry_run = 0;
    uint64_t min_len = 0;
    const char *path = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--dry-run") == 0)
            dry_run = 1;
        else if (strcmp(argv[i], "--min-len") == 0) {
            if (i + 1 >= argc || parse_size(argv[++i], &min_len) != 0) {
                fprintf(stderr, "invalid --min-len value\n");
                usage(argv[0]);
                return 2;
            }
        } else if (strncmp(argv[i], "--min-len=", 10) == 0) {
            if (parse_size(argv[i] + 10, &min_len) != 0) {
                fprintf(stderr, "invalid --min-len value\n");
                usage(argv[0]);
                return 2;
            }
        } else if (strcmp(argv[i], "-h") == 0 ||
                   strcmp(argv[i], "--help") == 0) {
            usage(argv[0]);
            return 0;
        } else if (strcmp(argv[i], "-V") == 0 ||
                   strcmp(argv[i], "--version") == 0) {
            printf("exfatrim %s\n", EXFATRIM_VERSION);
            return 0;
        } else if (argv[i][0] == '-') {
            fprintf(stderr, "unknown option: %s\n", argv[i]);
            usage(argv[0]);
            return 2;
        } else if (!path) {
            path = argv[i];
        } else {
            usage(argv[0]);
            return 2;
        }
    }
    if (!path) {
        usage(argv[0]);
        return 2;
    }

    char err[512] = {0};
    exoffline_t *off = exdev_offline_begin(path, err, sizeof err);
    if (!off) {
        fprintf(stderr, "error: %s\n", err);
        return 1;
    }

    int rc = 1;
    exdev_t *dev = NULL;
    ex_volume_t vol;
    memset(&vol, 0, sizeof vol);
    ex_extent_t *free_ext = NULL, *aligned = NULL;
    size_t nfree = 0, naligned = 0;

    dev = exdev_open(path, err, sizeof err);
    if (!dev) {
        fprintf(stderr, "error: %s\n", err);
        goto out;
    }
    uint64_t size = exdev_size(dev);
    if (ex_volume_open(dev_read_cb, dev, size, &vol, err, sizeof err) != 0) {
        fprintf(stderr, "error: %s\n", err);
        goto out;
    }
    const ex_boot_t *b = &vol.boot;
    printf("exFAT: sector=%u cluster=%u clusters=%u volume=%llu sectors\n",
           b->bytes_per_sector, b->bytes_per_sector * b->sectors_per_cluster,
           b->cluster_count, (unsigned long long)b->volume_length);

    /* The opened node is the volume itself, so no base sector is added.
     * partition_offset in the boot sector only describes the parent disk. */
    if (ex_volume_free_extents(&vol, 0, &free_ext, &nfree, err, sizeof err) !=
        0) {
        fprintf(stderr, "error: %s\n", err);
        goto out;
    }
    uint64_t free_bytes_total = 0;
    for (size_t i = 0; i < nfree; i++)
        free_bytes_total += free_ext[i].length;
    uint64_t cluster_bytes =
        (uint64_t)b->sectors_per_cluster * b->bytes_per_sector;
    size_t nbefore = nfree;
    if (min_len) {
        ex_extent_t *filtered = NULL;
        size_t nf = 0;
        if (ex_filter_min_len(free_ext, nfree, cluster_bytes, min_len,
                              &filtered, &nf) != 0) {
            fprintf(stderr, "error: out of memory\n");
            goto out;
        }
        free(free_ext);
        free_ext = filtered;
        nfree = nf;
    }
    if (getenv("EXFATRIM_DEBUG")) {
        uint64_t used = 0;
        for (uint32_t i = 0; i < vol.bitmap_bytes; i++)
            for (int k = 0; k < 8; k++)
                if (vol.bitmap[0][i] & (1u << k))
                    used++;
        printf("debug: bitmap set bits=%llu heap_byte=%llu\n",
               (unsigned long long)used,
               (unsigned long long)((uint64_t)vol.boot.cluster_heap_offset *
                                    vol.boot.bytes_per_sector));
    }

    struct ex_unmap_limits lim;
    memset(&lim, 0, sizeof lim);
    if (exdev_unmap_limits(dev, &lim, err, sizeof err) != 0) {
        fprintf(stderr, "error: %s\n", err);
        goto out;
    }
    if (lim.max_bytes == 0)
        lim.max_bytes = 128ULL * 1024 * 1024;
    if (lim.max_extents == 0)
        lim.max_extents = 256;
    if (ex_align_extents(free_ext, nfree, lim.align, size, &aligned,
                         &naligned) != 0) {
        fprintf(stderr, "error: out of memory\n");
        goto out;
    }
    uint64_t aligned_bytes = 0;
    for (size_t i = 0; i < naligned; i++)
        aligned_bytes += aligned[i].length;

    uint64_t free_bytes = 0;
    for (size_t i = 0; i < nfree; i++)
        free_bytes += free_ext[i].length;
    if (min_len) {
        printf("min-len: %llu bytes (cluster=%llu) kept %zu of %zu ranges, "
               "%llu of %llu bytes\n",
               (unsigned long long)min_len, (unsigned long long)cluster_bytes,
               nfree, nbefore, (unsigned long long)free_bytes,
               (unsigned long long)free_bytes_total);
    }
    printf("free: %llu bytes in %zu ranges; align=%llu -> %llu bytes in %zu "
           "ranges\n",
           (unsigned long long)free_bytes, nfree, (unsigned long long)lim.align,
           (unsigned long long)aligned_bytes, naligned);

    if (dry_run) {
        for (size_t i = 0; i < naligned; i++) {
            printf("  extent %zu: offset=%llu length=%llu\n", i,
                   (unsigned long long)aligned[i].offset,
                   (unsigned long long)aligned[i].length);
        }
        printf("dry-run: no UNMAP issued\n");
        rc = 0;
        goto out;
    }

    size_t sent_bytes = 0, batches = 0, done = 0;
    while (done < naligned) {
        size_t cnt = ex_chunk_extents(aligned, naligned, done, lim.max_bytes,
                                      lim.max_extents);
        if (exdev_unmap(dev, aligned + done, cnt, err, sizeof err) != 0) {
            fprintf(stderr, "error: unmap batch %zu failed: %s\n", batches,
                    err);
            goto out;
        }
        for (size_t i = 0; i < cnt; i++)
            sent_bytes += aligned[done + i].length;
        done += cnt;
        batches++;
    }
    printf("unmap: sent %llu bytes in %zu batches\n",
           (unsigned long long)sent_bytes, batches);
    rc = 0;

out:
    free(free_ext);
    free(aligned);
    if (dev)
        exdev_close(dev);
    ex_volume_close(&vol);
    exdev_offline_end(off);
    return rc;
}
