/* Windows backend: block device I/O, volume locking and DSM trim.
 * Not compiled on macOS; kept in sync with platform.h.
 */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include "platform.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <winioctl.h>

/* DSM batching limits. Windows storage splits a DSM request at the device's
 * UNMAP limits; keeping each descriptor at 1 GiB and each IOCTL at 4 GiB
 * avoids excessive round trips on multi-terabyte free extents while staying
 * within 32-bit SCSI UNMAP block counts. */
#define WIN_DSM_MAX_RANGES 256u
#define WIN_DSM_SPLIT_BYTES (1024ULL * 1024 * 1024)
#define WIN_DSM_MAX_BYTES (4ULL * 1024 * 1024 * 1024)

struct exdev {
    HANDLE h;
    uint64_t size;
    DWORD sector_size;
    int is_volume;
    int locked;
};

struct exoffline {
    int reserved;
};

static void seterr(char *err, size_t errsz, const char *fmt, ...) {
    if (!err || !errsz)
        return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, errsz, fmt, ap);
    va_end(ap);
}

/* Turn "I:" or "I:\" into "\\.\I:"; leave device paths unchanged. */
static int normalize_path(const char *path, char *out, size_t outsz) {
    if (!path || !path[0] || outsz == 0)
        return -1;
    if (((path[0] >= 'A' && path[0] <= 'Z') ||
         (path[0] >= 'a' && path[0] <= 'z')) &&
        path[1] == ':' &&
        (path[2] == '\0' ||
         ((path[2] == '\\' || path[2] == '/') && path[3] == '\0'))) {
        if (snprintf(out, outsz, "\\\\.\\%c:", path[0]) >= (int)outsz)
            return -1;
        return 0;
    }
    if (snprintf(out, outsz, "%s", path) >= (int)outsz)
        return -1;
    return 0;
}

static int is_volume_path(const char *p) {
    const char *q;
    if (strncmp(p, "\\\\.\\", 4) == 0)
        q = p + 4;
    else if (strncmp(p, "\\\\?\\Volume{", 11) == 0)
        return 1;
    else
        return 0;
    if (((q[0] >= 'A' && q[0] <= 'Z') || (q[0] >= 'a' && q[0] <= 'z')) &&
        q[1] == ':' && q[2] == '\0')
        return 1;
    if (strncmp(q, "Volume{", 7) == 0)
        return 1;
    return 0;
}

exoffline_t *exdev_offline_begin(const char *path, char *err, size_t errsz) {
    char norm[512];
    if (normalize_path(path, norm, sizeof norm) != 0) {
        seterr(err, errsz, "invalid device path");
        return NULL;
    }
    /* The Windows volume lock is taken in exdev_open on the same handle that
     * reads the bitmap and issues DSM trim; this function only validates the
     * path and provides the matching release object. */
    exoffline_t *off = calloc(1, sizeof *off);
    if (!off) {
        seterr(err, errsz, "out of memory");
        return NULL;
    }
    return off;
}

void exdev_offline_end(exoffline_t *off) {
    free(off);
}

static int read_exact(HANDLE h, uint64_t offset, void *buf, size_t len) {
    uint8_t *p = buf;
    while (len) {
        LARGE_INTEGER li;
        li.QuadPart = (LONGLONG)offset;
        if (!SetFilePointerEx(h, li, NULL, FILE_BEGIN))
            return -1;
        DWORD chunk = len > 0x100000u ? 0x100000u : (DWORD)len;
        DWORD got = 0;
        if (!ReadFile(h, p, chunk, &got, NULL) || got == 0)
            return -1;
        p += got;
        offset += (uint64_t)got;
        len -= (size_t)got;
    }
    return 0;
}

exdev_t *exdev_open(const char *path, char *err, size_t errsz) {
    char norm[512];
    if (normalize_path(path, norm, sizeof norm) != 0) {
        seterr(err, errsz, "invalid device path");
        return NULL;
    }

    HANDLE h = CreateFileA(norm, GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD e = GetLastError();
        if (e == ERROR_ACCESS_DENIED)
            seterr(err, errsz,
                   "CreateFile(%s) failed: access denied (run elevated): %lu",
                   norm, e);
        else
            seterr(err, errsz, "CreateFile(%s) failed: %lu", norm, e);
        return NULL;
    }

    int is_vol = is_volume_path(norm);
    int locked = 0;
    if (is_vol) {
        DWORD ret = 0;
        DWORD last = 0;
        for (int attempt = 0; attempt < 20; attempt++) {
            if (DeviceIoControl(h, FSCTL_LOCK_VOLUME, NULL, 0, NULL, 0, &ret,
                                NULL)) {
                locked = 1;
                break;
            }
            last = GetLastError();
            if (last != ERROR_SHARING_VIOLATION &&
                last != ERROR_LOCK_VIOLATION && last != ERROR_BUSY)
                break;
            Sleep(100);
        }
        if (!locked) {
            seterr(err, errsz,
                   "FSCTL_LOCK_VOLUME(%s) failed: %lu (close open files, "
                   "Explorer windows or programs using the volume)",
                   norm, last);
            CloseHandle(h);
            return NULL;
        }
    }

    GET_LENGTH_INFORMATION gli;
    DWORD ret = 0;
    if (!DeviceIoControl(h, IOCTL_DISK_GET_LENGTH_INFO, NULL, 0, &gli,
                         sizeof gli, &ret, NULL)) {
        DWORD e = GetLastError();
        seterr(err, errsz, "IOCTL_DISK_GET_LENGTH_INFO failed: %lu", e);
        if (locked)
            DeviceIoControl(h, FSCTL_UNLOCK_VOLUME, NULL, 0, NULL, 0, &ret,
                            NULL);
        CloseHandle(h);
        return NULL;
    }

    DWORD sector_size = 512;
    DISK_GEOMETRY_EX geo;
    if (DeviceIoControl(h, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, NULL, 0, &geo,
                        sizeof geo, &ret, NULL) &&
        geo.Geometry.BytesPerSector)
        sector_size = geo.Geometry.BytesPerSector;
    else {
        DISK_GEOMETRY dg;
        if (DeviceIoControl(h, IOCTL_DISK_GET_DRIVE_GEOMETRY, NULL, 0, &dg,
                            sizeof dg, &ret, NULL) &&
            dg.BytesPerSector)
            sector_size = dg.BytesPerSector;
    }
    if (sector_size == 0)
        sector_size = 512;

    exdev_t *dev = calloc(1, sizeof *dev);
    if (!dev) {
        if (locked)
            DeviceIoControl(h, FSCTL_UNLOCK_VOLUME, NULL, 0, NULL, 0, &ret,
                            NULL);
        CloseHandle(h);
        seterr(err, errsz, "out of memory");
        return NULL;
    }
    dev->h = h;
    dev->size = (uint64_t)gli.Length.QuadPart;
    dev->sector_size = sector_size;
    dev->is_volume = is_vol;
    dev->locked = locked;
    return dev;
}

void exdev_close(exdev_t *dev) {
    if (!dev)
        return;
    if (dev->locked) {
        DWORD ret = 0;
        DeviceIoControl(dev->h, FSCTL_UNLOCK_VOLUME, NULL, 0, NULL, 0, &ret,
                        NULL);
    }
    CloseHandle(dev->h);
    free(dev);
}

uint64_t exdev_size(const exdev_t *dev) {
    return dev->size;
}

int exdev_read(exdev_t *dev, uint64_t offset, void *buf, size_t len) {
    if (!dev || len == 0)
        return 0;
    uint64_t ss = dev->sector_size ? dev->sector_size : 512;
    uint64_t end = offset + (uint64_t)len;
    uint64_t astart = offset & ~(ss - 1);
    uint64_t aend = (end + ss - 1) & ~(ss - 1);
    if (astart == offset && aend == end)
        return read_exact(dev->h, offset, buf, len);
    if (aend < end)
        return -1;
    size_t alen = (size_t)(aend - astart);
    uint8_t *tmp = malloc(alen);
    if (!tmp)
        return -1;
    int rc = read_exact(dev->h, astart, tmp, alen);
    if (rc == 0)
        memcpy(buf, tmp + (size_t)(offset - astart), len);
    free(tmp);
    return rc;
}

int exdev_unmap_limits(exdev_t *dev, struct ex_unmap_limits *out, char *err,
                       size_t errsz) {
    memset(out, 0, sizeof *out);
    STORAGE_PROPERTY_QUERY q;
    memset(&q, 0, sizeof q);
    q.PropertyId = StorageDeviceTrimProperty;
    q.QueryType = PropertyStandardQuery;
    DEVICE_TRIM_DESCRIPTOR td;
    memset(&td, 0, sizeof td);
    DWORD ret = 0;
    if (DeviceIoControl(dev->h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof q,
                        &td, sizeof td, &ret, NULL)) {
        if (!td.TrimEnabled) {
            seterr(err, errsz,
                   "device does not advertise TRIM/UNMAP "
                   "(StorageDeviceTrimProperty TrimEnabled=0)");
            return -1;
        }
    }
    out->align = dev->sector_size ? dev->sector_size : 512;
    out->max_bytes = WIN_DSM_MAX_BYTES;
    out->max_extents = WIN_DSM_MAX_RANGES;
    return 0;
}

static int send_dsm_batch(exdev_t *dev, const DEVICE_DATA_SET_RANGE *ranges,
                          size_t count, char *err, size_t errsz) {
    const size_t hdr =
        (sizeof(DEVICE_MANAGE_DATA_SET_ATTRIBUTES) + 7u) & ~(size_t)7u;
    const size_t ranges_bytes = count * sizeof(DEVICE_DATA_SET_RANGE);
    const size_t total = hdr + ranges_bytes;
    uint8_t *buf = calloc(1, total);
    if (!buf) {
        seterr(err, errsz, "out of memory");
        return -1;
    }
    DEVICE_MANAGE_DATA_SET_ATTRIBUTES *ma = (void *)buf;
    ma->Size = (DWORD)sizeof *ma;
    ma->Action = DeviceDsmAction_Trim;
    ma->Flags = DEVICE_DSM_FLAG_TRIM_NOT_FS_ALLOCATED;
    ma->ParameterBlockOffset = 0;
    ma->ParameterBlockLength = 0;
    ma->DataSetRangesOffset = (DWORD)hdr;
    ma->DataSetRangesLength = (DWORD)ranges_bytes;
    memcpy(buf + hdr, ranges, ranges_bytes);

    DWORD ret = 0;
    BOOL ok = DeviceIoControl(dev->h,
                              IOCTL_STORAGE_MANAGE_DATA_SET_ATTRIBUTES, buf,
                              (DWORD)total, NULL, 0, &ret, NULL);
    DWORD e = GetLastError();
    if (getenv("EXFATRIM_DEBUG")) {
        static unsigned long long batch_no;
        fprintf(stderr, "dsm batch %llu: %zu ranges, %zu bytes, ok=%d err=%lu\n",
                ++batch_no, count, ranges_bytes, ok, ok ? 0 : e);
        fflush(stderr);
    }
    free(buf);
    if (!ok) {
        seterr(err, errsz,
               "DSM trim failed (%zu ranges, first offset=%llu len=%llu): "
               "%lu",
               count, (unsigned long long)ranges[0].StartingOffset,
               (unsigned long long)ranges[0].LengthInBytes, e);
        return -1;
    }
    return 0;
}

/* Send DSM trim for all extents. Large extents are split so every range and
 * every IOCTL stays within WIN_DSM_MAX_BYTES / WIN_DSM_MAX_RANGES. */
int exdev_unmap(exdev_t *dev, const ex_extent_t *ext, size_t n, char *err,
                size_t errsz) {
    if (n == 0)
        return 0;
    DEVICE_DATA_SET_RANGE batch[WIN_DSM_MAX_RANGES];
    size_t count = 0;
    uint64_t batch_bytes = 0;

    for (size_t i = 0; i < n; i++) {
        uint64_t off = ext[i].offset;
        uint64_t rem = ext[i].length;
        while (rem) {
            uint64_t piece =
                rem > WIN_DSM_SPLIT_BYTES ? WIN_DSM_SPLIT_BYTES : rem;
            if (count == WIN_DSM_MAX_RANGES ||
                (count > 0 && batch_bytes + piece > WIN_DSM_MAX_BYTES)) {
                if (send_dsm_batch(dev, batch, count, err, errsz) != 0)
                    return -1;
                count = 0;
                batch_bytes = 0;
            }
            batch[count].StartingOffset = (LONGLONG)off;
            batch[count].LengthInBytes = (DWORDLONG)piece;
            count++;
            batch_bytes += piece;
            off += piece;
            rem -= piece;
        }
    }
    if (count > 0)
        return send_dsm_batch(dev, batch, count, err, errsz);
    return 0;
}
#endif
