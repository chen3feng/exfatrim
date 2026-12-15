/* Windows backend: block device I/O and DSM trim.
 * Not compiled on macOS; kept in sync with platform.h.
 */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include "platform.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <winioctl.h>

#ifndef IOCTL_STORAGE_MANAGE_DATA_SET_ATTRIBUTES
#define IOCTL_STORAGE_MANAGE_DATA_SET_ATTRIBUTES 0x002D1405
#endif

struct exdev {
    HANDLE h;
    uint64_t size;
};

exdev_t *exdev_open(const char *path, char *err, size_t errsz) {
    HANDLE h =
        CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                    NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        if (err && errsz)
            snprintf(err, errsz, "CreateFile(%s) failed: %lu", path,
                     GetLastError());
        return NULL;
    }
    GET_LENGTH_INFORMATION gli;
    DWORD ret = 0;
    if (!DeviceIoControl(h, IOCTL_DISK_GET_LENGTH_INFO, NULL, 0, &gli,
                         sizeof gli, &ret, NULL)) {
        if (err && errsz)
            snprintf(err, errsz, "IOCTL_DISK_GET_LENGTH_INFO failed: %lu",
                     GetLastError());
        CloseHandle(h);
        return NULL;
    }
    exdev_t *dev = calloc(1, sizeof *dev);
    if (!dev) {
        CloseHandle(h);
        return NULL;
    }
    dev->h = h;
    dev->size = (uint64_t)gli.Length.QuadPart;
    return dev;
}
void exdev_close(exdev_t *dev) {
    if (dev) {
        CloseHandle(dev->h);
        free(dev);
    }
}
uint64_t exdev_size(const exdev_t *dev) {
    return dev->size;
}

int exdev_read(exdev_t *dev, uint64_t offset, void *buf, size_t len) {
    OVERLAPPED ov;
    memset(&ov, 0, sizeof ov);
    ov.Offset = (DWORD)(offset & 0xFFFFFFFFu);
    ov.OffsetHigh = (DWORD)(offset >> 32);
    DWORD got = 0;
    if (!ReadFile(dev->h, buf, (DWORD)len, &got, &ov) || got != len)
        return -1;
    return 0;
}

int exdev_unmap_limits(exdev_t *dev, struct ex_unmap_limits *out, char *err,
                       size_t errsz) {
    (void)dev;
    (void)err;
    (void)errsz;
    memset(out, 0, sizeof *out);
    out->align = 0; /* caller falls back; STORAGE_QUERY strip size via IOCTL */
    out->max_bytes = 0; /* 0 = device default */
    out->max_extents = 64;
    return 0;
}

/* DSM trim, see MSDN IOCTL_STORAGE_MANAGE_DATA_SET_ATTRIBUTES and
 * DEVICE_DATA_SET_RANGE. A trim DSM has no parameter block. */
int exdev_unmap(exdev_t *dev, const ex_extent_t *ext, size_t n, char *err,
                size_t errsz) {
    if (n == 0)
        return 0;
    size_t hdr = sizeof(DEVICE_MANAGE_DATA_SET_ATTRIBUTES);
    size_t need = hdr + n * sizeof(DEVICE_DATA_SET_RANGE);
    uint8_t *buf = calloc(1, need ? need : 1);
    if (!buf)
        return -1;
    DEVICE_MANAGE_DATA_SET_ATTRIBUTES *ma = (void *)buf;
    ma->Size = (DWORD)sizeof *ma;
    ma->Action = DeviceDsmAction_Trim;
    ma->Flags = 0;
    ma->ParameterBlockOffset = (DWORD)hdr;
    ma->ParameterBlockLength = 0;
    ma->DataSetRangesOffset = (DWORD)hdr;
    ma->DataSetRangesLength = (DWORD)(n * sizeof(DEVICE_DATA_SET_RANGE));
    DEVICE_DATA_SET_RANGE *r = (void *)(buf + hdr);
    for (size_t i = 0; i < n; i++) {
        r[i].StartingOffset = ext[i].offset;
        r[i].LengthInBytes = ext[i].length;
    }
    DWORD ret = 0;
    BOOL ok = DeviceIoControl(dev->h, IOCTL_STORAGE_MANAGE_DATA_SET_ATTRIBUTES,
                              buf, (DWORD)need, NULL, 0, &ret, NULL);
    DWORD e = GetLastError();
    free(buf);
    if (!ok) {
        if (err && errsz)
            snprintf(err, errsz, "DSM trim failed: %lu", e);
        return -1;
    }
    return 0;
}
#endif
