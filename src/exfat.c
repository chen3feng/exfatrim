/* Portable exFAT allocation-bitmap parser and free-range calculator. */
#include "exfatrim.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint16_t rd16(const uint8_t *p) {
    return (uint16_t)(p[0] | (p[1] << 8));
}
static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}
static uint64_t rd64(const uint8_t *p) {
    return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}

static void seterr(char *err, size_t errsz, const char *msg) {
    if (err && errsz)
        snprintf(err, errsz, "%s", msg);
}

int ex_boot_parse(const uint8_t *s, size_t len, ex_boot_t *out, char *err,
                  size_t errsz) {
    if (len < 512) {
        seterr(err, errsz, "boot sector too short");
        return -1;
    }
    if (memcmp(s + 3, "EXFAT   ", 8) != 0) {
        seterr(err, errsz, "not an exFAT boot sector (bad signature)");
        return -1;
    }
    uint8_t bps_shift = s[108], spc_shift = s[109];
    if (bps_shift < 9 || bps_shift > 12) {
        seterr(err, errsz, "invalid bytes-per-sector shift");
        return -1;
    }
    if (spc_shift > 25 - bps_shift) {
        seterr(err, errsz, "invalid sectors-per-cluster shift");
        return -1;
    }
    ex_boot_t b;
    memset(&b, 0, sizeof b);
    b.bytes_per_sector = 1u << bps_shift;
    b.sectors_per_cluster = 1u << spc_shift;
    b.volume_length = rd64(s + 72);
    b.fat_offset = rd32(s + 80);
    b.fat_length = rd32(s + 84);
    b.cluster_heap_offset = rd32(s + 88);
    b.cluster_count = rd32(s + 92);
    b.root_cluster = rd32(s + 96);
    b.partition_offset = rd64(s + 64);
    b.number_of_fats = s[110];
    b.volume_flags = rd16(s + 106);

    if (b.number_of_fats != 1 && b.number_of_fats != 2) {
        seterr(err, errsz, "invalid number of FATs");
        return -1;
    }
    if (b.volume_flags & 0x0004) {
        seterr(err, errsz, "volume has media failure flag set");
        return -1;
    }
    if (b.volume_flags & 0x0002) {
        seterr(err, errsz, "volume is dirty; run fsck_exfat first");
        return -1;
    }
    if (b.fat_length == 0 || b.cluster_count == 0) {
        seterr(err, errsz, "zero FAT length or cluster count");
        return -1;
    }
    if ((uint64_t)b.fat_offset + (uint64_t)b.fat_length * b.number_of_fats >
        b.cluster_heap_offset) {
        seterr(err, errsz, "FAT area overlaps cluster heap");
        return -1;
    }
    uint64_t heap_sectors = (uint64_t)b.cluster_count * b.sectors_per_cluster;
    uint64_t heap_end = (uint64_t)b.cluster_heap_offset + heap_sectors;
    if (heap_end > b.volume_length) {
        seterr(err, errsz, "cluster heap exceeds volume length");
        return -1;
    }
    if (b.root_cluster < 2 || b.root_cluster >= b.cluster_count + 2) {
        seterr(err, errsz, "root cluster out of range");
        return -1;
    }
    uint64_t fat_min =
        ((uint64_t)(b.cluster_count + 2) * 4 + b.bytes_per_sector - 1) /
        b.bytes_per_sector;
    if (b.fat_length < fat_min) {
        seterr(err, errsz, "FAT too small for cluster count");
        return -1;
    }
    *out = b;
    return 0;
}

/* --- device helpers relative to the volume start --- */

typedef struct {
    ex_read_fn rd;
    void *ctx;
    const ex_boot_t *b;
    uint32_t cluster_bytes;
    uint64_t heap_byte;
} volreader_t;

static uint64_t cluster_offset(const volreader_t *vr, uint32_t cluster) {
    return vr->heap_byte + (uint64_t)(cluster - 2) * vr->cluster_bytes;
}

static uint32_t fat_get(const volreader_t *vr, uint32_t cluster) {
    uint8_t buf[4];
    uint64_t off = (uint64_t)vr->b->fat_offset * vr->b->bytes_per_sector +
                   (uint64_t)cluster * 4;
    if (vr->rd(vr->ctx, off, buf, 4) != 0)
        return 0xFFFFFFFF;
    return rd32(buf);
}

static int cluster_valid(const ex_boot_t *b, uint32_t c) {
    return c >= 2 && c < b->cluster_count + 2;
}

/* Read a cluster chain starting at first. If min_bytes == 0, read the whole
 * chain; otherwise read at least min_bytes. Returns 0 on success. */
static int read_chain(const volreader_t *vr, uint32_t first, uint8_t **out,
                      size_t min_bytes, size_t *out_bytes, char *err,
                      size_t errsz) {
    uint32_t cluster_bytes = vr->cluster_bytes;
    uint32_t max_clusters = vr->b->cluster_count;
    size_t need_clusters =
        min_bytes ? (min_bytes + cluster_bytes - 1) / cluster_bytes : 1;
    if (need_clusters == 0)
        need_clusters = 1;
    size_t alloc = need_clusters > max_clusters ? max_clusters : need_clusters;
    uint8_t *buf = malloc(alloc * cluster_bytes);
    if (!buf) {
        seterr(err, errsz, "out of memory");
        return -1;
    }

    uint32_t c = first;
    size_t got = 0;
    uint32_t hops = 0;
    while (cluster_valid(vr->b, c) && (min_bytes == 0 || got < min_bytes)) {
        if (hops++ >= max_clusters) {
            free(buf);
            seterr(err, errsz, "cluster chain loop detected");
            return -1;
        }
        if (got == alloc * cluster_bytes) {
            if (alloc >= max_clusters) {
                free(buf);
                seterr(err, errsz, "cluster chain too long");
                return -1;
            }
            size_t nalloc = alloc * 2;
            if (nalloc > max_clusters)
                nalloc = max_clusters;
            uint8_t *nb = realloc(buf, nalloc * cluster_bytes);
            if (!nb) {
                free(buf);
                seterr(err, errsz, "out of memory");
                return -1;
            }
            buf = nb;
            alloc = nalloc;
        }
        if (vr->rd(vr->ctx, cluster_offset(vr, c), buf + got, cluster_bytes) !=
            0) {
            free(buf);
            seterr(err, errsz, "device read failed");
            return -1;
        }
        got += cluster_bytes;
        uint32_t next = fat_get(vr, c);
        if (next >= 0xFFFFFFF8)
            break;
        if (!cluster_valid(vr->b, next)) {
            free(buf);
            seterr(err, errsz, "invalid FAT entry in chain");
            return -1;
        }
        c = next;
    }
    if (min_bytes && got < min_bytes) {
        free(buf);
        seterr(err, errsz, "cluster chain ended early");
        return -1;
    }
    *out = buf;
    if (out_bytes)
        *out_bytes = got;
    return 0;
}

void ex_volume_close(ex_volume_t *vol) {
    if (!vol)
        return;
    for (int i = 0; i < EX_MAX_BITMAPS; i++) {
        free(vol->bitmap[i]);
        vol->bitmap[i] = NULL;
    }
    vol->bitmap_count = 0;
}

int ex_volume_open(ex_read_fn rd, void *ctx, uint64_t device_bytes,
                   ex_volume_t *vol, char *err, size_t errsz) {
    memset(vol, 0, sizeof *vol);
    uint8_t sec[512];
    if (rd(ctx, 0, sec, sizeof sec) != 0) {
        seterr(err, errsz, "cannot read boot sector");
        return -1;
    }
    if (ex_boot_parse(sec, sizeof sec, &vol->boot, err, errsz) != 0)
        return -1;

    const ex_boot_t *b = &vol->boot;
    volreader_t vr = {rd, ctx, b, b->bytes_per_sector * b->sectors_per_cluster,
                      (uint64_t)b->cluster_heap_offset * b->bytes_per_sector};
    uint64_t need_bytes = (uint64_t)b->volume_length * b->bytes_per_sector;
    if (device_bytes && need_bytes > device_bytes) {
        seterr(err, errsz, "device smaller than volume length");
        return -1;
    }

    /* Walk the root directory chain and collect allocation bitmaps.
     * One bitmap entry for FAT12/16/32 mode, two for TexFAT (id 0 and 1). */
    uint32_t bm_first[EX_MAX_BITMAPS] = {0};
    uint64_t bm_data_len[EX_MAX_BITMAPS] = {0};
    int bm_seen[EX_MAX_BITMAPS] = {0};
    uint8_t *cluster = malloc(vr.cluster_bytes);
    if (!cluster) {
        seterr(err, errsz, "out of memory");
        return -1;
    }
    uint32_t c = b->root_cluster;
    uint32_t hops = 0;
    int done = 0;
    while (!done && cluster_valid(b, c)) {
        if (hops++ >= b->cluster_count) {
            free(cluster);
            seterr(err, errsz, "root directory loop detected");
            return -1;
        }
        if (rd(ctx, cluster_offset(&vr, c), cluster, vr.cluster_bytes) != 0) {
            free(cluster);
            seterr(err, errsz, "device read failed");
            return -1;
        }
        for (size_t off = 0; off + 32 <= vr.cluster_bytes; off += 32) {
            uint8_t t = cluster[off];
            if (t == 0x00) {
                done = 1;
                break;
            }
            if (t == 0x81) {
                int id = cluster[off + 1] & 1;
                if (id < EX_MAX_BITMAPS) {
                    bm_first[id] = rd32(cluster + off + 20);
                    bm_data_len[id] = rd64(cluster + off + 24);
                    bm_seen[id] = 1;
                }
            }
        }
        uint32_t next = fat_get(&vr, c);
        if (next >= 0xFFFFFFF8)
            break;
        if (!cluster_valid(b, next)) {
            free(cluster);
            seterr(err, errsz, "invalid FAT entry in root chain");
            return -1;
        }
        c = next;
    }
    free(cluster);

    int expected = b->number_of_fats == 2 ? 2 : 1;
    for (int i = 0; i < expected; i++) {
        if (!bm_seen[i]) {
            ex_volume_close(vol);
            seterr(err, errsz, "allocation bitmap directory entry missing");
            return -1;
        }
    }
    vol->bitmap_bytes = ((size_t)b->cluster_count + 7) / 8;
    for (int i = 0; i < expected; i++) {
        if (bm_data_len[i] < vol->bitmap_bytes) {
            ex_volume_close(vol);
            seterr(err, errsz, "allocation bitmap too small");
            return -1;
        }
        if (!cluster_valid(b, bm_first[i])) {
            ex_volume_close(vol);
            seterr(err, errsz, "allocation bitmap first cluster out of range");
            return -1;
        }
        uint8_t *bm = NULL;
        if (read_chain(&vr, bm_first[i], &bm, vol->bitmap_bytes, NULL, err,
                       errsz) != 0) {
            ex_volume_close(vol);
            return -1;
        }
        vol->bitmap[i] = bm;
        vol->bitmap_count++;
    }
    return 0;
}

static int cluster_is_free(const ex_volume_t *vol, uint32_t idx) {
    for (int i = 0; i < vol->bitmap_count; i++) {
        if ((vol->bitmap[i][idx >> 3] >> (idx & 7)) & 1)
            return 0;
    }
    return 1;
}

int ex_volume_free_extents(const ex_volume_t *vol, uint64_t base_sector,
                           ex_extent_t **out, size_t *outn, char *err,
                           size_t errsz) {
    *out = NULL;
    *outn = 0;
    const ex_boot_t *b = &vol->boot;
    uint64_t bps = b->bytes_per_sector;
    uint64_t cluster_bytes = (uint64_t)b->sectors_per_cluster * bps;
    uint64_t heap_byte =
        (uint64_t)b->cluster_heap_offset * bps + base_sector * bps;

    size_t cap = 64, n = 0;
    ex_extent_t *ext = malloc(cap * sizeof *ext);
    if (!ext) {
        seterr(err, errsz, "out of memory");
        return -1;
    }

    uint32_t c = 0;
    while (c < b->cluster_count) {
        while (c < b->cluster_count && !cluster_is_free(vol, c))
            c++;
        if (c >= b->cluster_count)
            break;
        uint32_t start = c;
        while (c < b->cluster_count && cluster_is_free(vol, c))
            c++;
        uint32_t len = c - start;
        if (n == cap) {
            size_t ncap = cap * 2;
            ex_extent_t *ne = realloc(ext, ncap * sizeof *ne);
            if (!ne) {
                free(ext);
                seterr(err, errsz, "out of memory");
                return -1;
            }
            ext = ne;
            cap = ncap;
        }
        ext[n].offset = heap_byte + (uint64_t)start * cluster_bytes;
        ext[n].length = (uint64_t)len * cluster_bytes;
        n++;
    }
    *out = ext;
    *outn = n;
    return 0;
}

int ex_filter_min_len(const ex_extent_t *in, size_t n, uint64_t cluster_bytes,
                      uint64_t min_bytes, ex_extent_t **out, size_t *outn) {
    *out = NULL;
    *outn = 0;
    if (cluster_bytes == 0)
        return -1;
    ex_extent_t *res = malloc((n ? n : 1) * sizeof *res);
    if (!res)
        return -1;
    uint64_t min_clusters = min_bytes / cluster_bytes;
    size_t m = 0;
    for (size_t i = 0; i < n; i++) {
        uint64_t clusters = in[i].length / cluster_bytes;
        if (clusters >= min_clusters && in[i].length > 0) {
            res[m++] = in[i];
        }
    }
    *out = res;
    *outn = m;
    return 0;
}

int ex_align_extents(const ex_extent_t *in, size_t n, uint64_t align,
                     uint64_t device_bytes, ex_extent_t **out, size_t *outn) {
    *out = NULL;
    *outn = 0;
    if (align == 0)
        align = 1;
    ex_extent_t *res = malloc((n ? n : 1) * sizeof *res);
    if (!res)
        return -1;
    size_t m = 0;
    for (size_t i = 0; i < n; i++) {
        if (in[i].length == 0)
            continue;
        uint64_t start = in[i].offset;
        uint64_t end = start + in[i].length;
        if (start % align)
            start += align - (start % align);
        end -= end % align;
        if (device_bytes && end > device_bytes)
            end = device_bytes;
        if (end <= start)
            continue;
        if (m && res[m - 1].offset + res[m - 1].length == start) {
            res[m - 1].length += end - start;
        } else {
            res[m].offset = start;
            res[m].length = end - start;
            m++;
        }
    }
    *out = res;
    *outn = m;
    return 0;
}

size_t ex_chunk_extents(const ex_extent_t *ext, size_t n, size_t start,
                        uint64_t max_bytes, size_t max_extents) {
    if (start >= n)
        return 0;
    if (max_extents == 0)
        max_extents = 1;
    size_t count = 0;
    uint64_t bytes = 0;
    while (start + count < n && count < max_extents) {
        uint64_t l = ext[start + count].length;
        if (count > 0 && max_bytes && bytes + l > max_bytes)
            break;
        bytes += l;
        count++;
    }
    return count;
}
