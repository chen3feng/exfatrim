/* Platform backend interface: block device access and unmount/claim.
 * Implemented by platform_macos.c and platform_windows.c.
 */
#ifndef EXFATRIM_PLATFORM_H
#define EXFATRIM_PLATFORM_H

#include <stddef.h>
#include <stdint.h>

#include "exfatrim.h"

typedef struct exdev exdev_t;

/* Open the block device node (e.g. /dev/rdisk5s1 or \\.\PhysicalDrive2)
 * for reading and issuing unmap. Returns NULL on failure. */
exdev_t *exdev_open(const char *path, char *err, size_t errsz);
void exdev_close(exdev_t *dev);

/* Total size of the device node in bytes (partition size for a slice). */
uint64_t exdev_size(const exdev_t *dev);

/* Read bytes at offset. Returns 0 on success. */
int exdev_read(exdev_t *dev, uint64_t offset, void *buf, size_t len);

/* Alignment and limits for unmap requests, in bytes / extent counts.
 * align is the discard granularity (0 when the device does not report one;
 * caller falls back to the physical block size). */
struct ex_unmap_limits {
    uint64_t align;
    uint64_t max_bytes;
    size_t   max_extents;
};
int exdev_unmap_limits(exdev_t *dev, struct ex_unmap_limits *out,
                       char *err, size_t errsz);

/* Issue one unmap batch. Returns 0 on success, -1 on failure. */
int exdev_unmap(exdev_t *dev, const ex_extent_t *ext, size_t n,
                char *err, size_t errsz);

/* Exclusive offline access to the volume(s) on the device node.
 * On success the device is unmounted and no auto-mount can occur until
 * exdev_offline_release. reclaim != 0 remembers whether it was mounted. */
typedef struct exoffline exoffline_t;
exoffline_t *exdev_offline_begin(const char *path, char *err, size_t errsz);
void exdev_offline_end(exoffline_t *off);

#endif
