/* macOS backend: block device I/O and DKIOCUNMAP. */
#include "platform.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/disk.h>
#include <sys/ioctl.h>
#include <unistd.h>

struct exdev {
    int fd;
    uint64_t size;
};

exdev_t *exdev_open(const char *path, char *err, size_t errsz) {
    int fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd < 0)
        fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        if (err && errsz)
            snprintf(err, errsz, "open %s: %s", path, strerror(errno));
        return NULL;
    }
    uint32_t bsize = 0;
    uint64_t bcount = 0;
    if (ioctl(fd, DKIOCGETBLOCKSIZE, &bsize) != 0 ||
        ioctl(fd, DKIOCGETBLOCKCOUNT, &bcount) != 0 || bsize == 0) {
        if (err && errsz)
            snprintf(err, errsz, "ioctl block geometry on %s: %s", path,
                     strerror(errno));
        close(fd);
        return NULL;
    }
    exdev_t *dev = calloc(1, sizeof *dev);
    if (!dev) {
        close(fd);
        return NULL;
    }
    dev->fd = fd;
    dev->size = (uint64_t)bsize * bcount;
    return dev;
}

void exdev_close(exdev_t *dev) {
    if (!dev)
        return;
    close(dev->fd);
    free(dev);
}

uint64_t exdev_size(const exdev_t *dev) {
    return dev->size;
}

int exdev_read(exdev_t *dev, uint64_t offset, void *buf, size_t len) {
    uint8_t *p = buf;
    while (len) {
        ssize_t n = pread(dev->fd, p, len, (off_t)offset);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (n == 0)
            return -1;
        p += n;
        offset += (uint64_t)n;
        len -= (size_t)n;
    }
    return 0;
}

int exdev_unmap_limits(exdev_t *dev, struct ex_unmap_limits *out, char *err,
                       size_t errsz) {
    memset(out, 0, sizeof *out);
    uint32_t features = 0;
    if (ioctl(dev->fd, DKIOCGETFEATURES, &features) == 0) {
        if (!(features & DK_FEATURE_UNMAP)) {
            if (err && errsz) {
                snprintf(err, errsz,
                         "device does not advertise UNMAP (DK_FEATURE_UNMAP)");
            }
            return -1;
        }
    }
    /* Alignment: no public ioctl returns the UNMAP granularity.
     * DKIOCGETMINSEGMENTALIGNMENTBYTECOUNT describes command segments,
     * not discard alignment (it can report small values like 4 bytes).
     * Use the physical block size as a safe, conservative granularity;
     * the exFAT cluster heap is a multiple of it. */
    uint64_t align = 0;
    uint32_t pbs = 0;
    if (ioctl(dev->fd, DKIOCGETPHYSICALBLOCKSIZE, &pbs) == 0 && pbs)
        align = pbs;
    out->align = align;
    /* Limits: system reads of the device may be bounded, but unmap on a
     * USB/UAS disk accepts many descriptors; use conservative defaults. */
    uint64_t maxbytes = 0;
    if (ioctl(dev->fd, DKIOCGETMAXBYTECOUNTWRITE, &maxbytes) != 0 || !maxbytes)
        maxbytes = 128ULL * 1024 * 1024;
    out->max_bytes = maxbytes;
    out->max_extents = 256;
    return 0;
}

int exdev_unmap(exdev_t *dev, const ex_extent_t *ext, size_t n, char *err,
                size_t errsz) {
    if (n == 0)
        return 0;
    dk_extent_t *de = calloc(n, sizeof *de);
    if (!de) {
        if (err && errsz)
            snprintf(err, errsz, "out of memory");
        return -1;
    }
    for (size_t i = 0; i < n; i++) {
        de[i].offset = ext[i].offset;
        de[i].length = ext[i].length;
    }
    dk_unmap_t req;
    memset(&req, 0, sizeof req);
    req.extents = de;
    req.extentsCount = (uint32_t)n;
    int rc = ioctl(dev->fd, DKIOCUNMAP, &req);
    int saved = errno;
    free(de);
    if (rc != 0) {
        if (err && errsz)
            snprintf(err, errsz, "DKIOCUNMAP: %s", strerror(saved));
        return -1;
    }
    return 0;
}
