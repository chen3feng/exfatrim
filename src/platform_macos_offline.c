/* macOS offline handling: unmount via DiskArbitration, claim the disk so it
 * cannot be auto-mounted while we operate on it. */
#include <CoreFoundation/CoreFoundation.h>
#include <DiskArbitration/DiskArbitration.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>

#include "platform.h"

struct exoffline {
    DASessionRef session;
    DADiskRef disk;
    int claimed;
    int was_mounted;
};

static void dissenter_string(DADissenterRef d, char *buf, size_t sz) {
    CFStringRef s = d ? DADissenterGetStatusString(d) : NULL;
    if (s && CFStringGetCString(s, buf, (CFIndex)sz, kCFStringEncodingUTF8))
        return;
    snprintf(buf, sz, "unknown error");
}

/* Copy the BSD slice name without /dev/ prefix from a path like
 * /dev/disk5s1 or /dev/rdisk5s1. Returns 0 on success. */
static int bsd_name_from_path(const char *path, char *out, size_t sz) {
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    if (strncmp(base, "rdisk", 5) == 0)
        base += 1;
    else if (strncmp(base, "disk", 4) != 0)
        return -1;
    if (strlen(base) >= sz)
        return -1;
    snprintf(out, sz, "%s", base);
    return 0;
}

/* Is the slice currently in the mounted-filesystem table? */
static int slice_is_mounted(const char *bsd) {
    struct statfs *mnt;
    int n = getmntinfo(&mnt, MNT_NOWAIT);
    char dev[256];
    snprintf(dev, sizeof dev, "/dev/%s", bsd);
    for (int i = 0; i < n; i++) {
        if (strcmp(mnt[i].f_mntfromname, dev) == 0)
            return 1;
    }
    return 0;
}

typedef struct {
    int done;
    int rc;
    char msg[256];
} waitctx_t;

static void unmount_cb(DADiskRef disk, DADissenterRef dissenter, void *ctx) {
    (void)disk;
    waitctx_t *w = ctx;
    if (dissenter) {
        w->rc = -1;
        dissenter_string(dissenter, w->msg, sizeof w->msg);
    } else {
        w->rc = 0;
    }
    w->done = 1;
}

static void claim_cb(DADiskRef disk, DADissenterRef dissenter, void *ctx) {
    (void)disk;
    waitctx_t *w = ctx;
    if (dissenter) {
        w->rc = -1;
        dissenter_string(dissenter, w->msg, sizeof w->msg);
    } else {
        w->rc = 0;
    }
    w->done = 1;
}

static int wait_cb(waitctx_t *w) {
    CFAbsoluteTime deadline = CFAbsoluteTimeGetCurrent() + 30.0;
    while (!w->done) {
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, false);
        if (CFAbsoluteTimeGetCurrent() > deadline)
            return -1;
    }
    return w->rc;
}

static DADissenterRef release_cb(DADiskRef disk, void *ctx) {
    (void)disk;
    (void)ctx;
    return NULL;
}

exoffline_t *exdev_offline_begin(const char *path, char *err, size_t errsz) {
    char bsd[64];
    if (bsd_name_from_path(path, bsd, sizeof bsd) != 0) {
        snprintf(err, errsz, "cannot derive BSD disk name from %s", path);
        return NULL;
    }
    exoffline_t *off = calloc(1, sizeof *off);
    if (!off)
        return NULL;
    off->session = DASessionCreate(kCFAllocatorDefault);
    if (!off->session) {
        snprintf(err, errsz, "DASessionCreate failed");
        free(off);
        return NULL;
    }
    off->disk = DADiskCreateFromBSDName(kCFAllocatorDefault, off->session, bsd);
    if (!off->disk) {
        snprintf(err, errsz, "DADiskCreateFromBSDName(%s) failed", bsd);
        CFRelease(off->session);
        free(off);
        return NULL;
    }
    DASessionScheduleWithRunLoop(off->session, CFRunLoopGetCurrent(),
                                 kCFRunLoopDefaultMode);

    CFDictionaryRef desc = DADiskCopyDescription(off->disk);
    if (desc) {
        CFURLRef url =
            CFDictionaryGetValue(desc, kDADiskDescriptionVolumePathKey);
        off->was_mounted = (url != NULL);
        CFRelease(desc);
    }
    off->was_mounted = off->was_mounted || slice_is_mounted(bsd);

    if (off->was_mounted) {
        waitctx_t w = {0};
        DADiskUnmount(off->disk, kDADiskUnmountOptionDefault, unmount_cb, &w);
        if (wait_cb(&w) != 0) {
            snprintf(err, errsz, "unmount %s failed: %s", bsd,
                     w.done ? w.msg : "timeout");
            DADiskUnclaim(off->disk);
            goto fail;
        }
        if (slice_is_mounted(bsd)) {
            snprintf(err, errsz, "volume on %s still mounted after unmount",
                     bsd);
            goto fail;
        }
    }

    waitctx_t w = {0};
    DADiskClaim(off->disk, kDADiskClaimOptionDefault, release_cb, NULL,
                claim_cb, &w);
    if (wait_cb(&w) != 0) {
        snprintf(err, errsz, "claim %s failed: %s", bsd,
                 w.done ? w.msg : "timeout");
        goto fail;
    }
    off->claimed = 1;
    return off;

fail:
    DASessionUnscheduleFromRunLoop(off->session, CFRunLoopGetCurrent(),
                                   kCFRunLoopDefaultMode);
    CFRelease(off->disk);
    CFRelease(off->session);
    free(off);
    return NULL;
}

void exdev_offline_end(exoffline_t *off) {
    if (!off)
        return;
    if (off->claimed)
        DADiskUnclaim(off->disk);
    DASessionUnscheduleFromRunLoop(off->session, CFRunLoopGetCurrent(),
                                   kCFRunLoopDefaultMode);
    /* Give the daemon a moment to process the unclaim before releasing. */
    for (int i = 0; i < 10; i++)
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.02, false);
    CFRelease(off->disk);
    CFRelease(off->session);
    free(off);
}
