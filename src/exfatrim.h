/* Portable exFAT allocation-bitmap parser and free-range calculator.
 * No OS dependencies; shared by macOS and Windows backends.
 */
#ifndef EXFATRIM_H
#define EXFATRIM_H

#include <stddef.h>
#include <stdint.h>

/* Byte offset and length on the block device. */
typedef struct {
    uint64_t offset;
    uint64_t length;
} ex_extent_t;

/* Read len bytes at absolute offset. Return 0 on success, -1 on error. */
typedef int (*ex_read_fn)(void *ctx, uint64_t offset, void *buf, size_t len);

typedef struct {
    uint32_t bytes_per_sector;
    uint32_t sectors_per_cluster;
    uint64_t volume_length;        /* in sectors */
    uint64_t partition_offset;     /* in sectors, relative to whole disk */
    uint32_t fat_offset;           /* in sectors */
    uint32_t fat_length;           /* in sectors */
    uint32_t cluster_heap_offset;  /* in sectors */
    uint32_t cluster_count;
    uint32_t root_cluster;
    uint8_t  number_of_fats;
    uint16_t volume_flags;
} ex_boot_t;

#define EX_MAX_BITMAPS 2

typedef struct {
    ex_boot_t boot;
    uint8_t *bitmap[EX_MAX_BITMAPS];
    size_t bitmap_bytes; /* bytes needed per bitmap: ceil(cluster_count / 8) */
    int bitmap_count;
} ex_volume_t;

/* Parse a 512-byte boot sector. Rejects dirty/media-failure volumes. */
int ex_boot_parse(const uint8_t *sector, size_t len, ex_boot_t *out,
                  char *err, size_t errsz);

/* Read boot sector, root directory, and all allocation bitmaps. */
int ex_volume_open(ex_read_fn rd, void *ctx, uint64_t device_bytes,
                   ex_volume_t *vol, char *err, size_t errsz);
void ex_volume_close(ex_volume_t *vol);

/* Return free cluster runs as byte extents relative to the opened device.
 * base_sector is added to every LBA (0 for a partition node, or
 * boot.partition_offset for a whole-disk node). Caller frees *out. */
int ex_volume_free_extents(const ex_volume_t *vol, uint64_t base_sector,
                           ex_extent_t **out, size_t *outn,
                           char *err, size_t errsz);

/* FITRIM-compatible minimum length filter. Runs are measured in whole
 * clusters (length / cluster_bytes). A run is kept when its cluster count is
 * >= floor(min_bytes / cluster_bytes), matching Linux exfat_trim_fs.
 * min_bytes == 0 keeps every run. Caller frees *out. */
int ex_filter_min_len(const ex_extent_t *in, size_t n, uint64_t cluster_bytes,
                      uint64_t min_bytes, ex_extent_t **out, size_t *outn);

/* Round extent boundaries inwards to align bytes (start up, end down),
 * clamp to device_bytes when nonzero, drop empty results, merge adjacent
 * results. Caller frees *out. */
int ex_align_extents(const ex_extent_t *in, size_t n, uint64_t align,
                     uint64_t device_bytes, ex_extent_t **out, size_t *outn);

/* Number of extents starting at start that fit within max_bytes and
 * max_extents. Always takes at least one extent when start < n. */
size_t ex_chunk_extents(const ex_extent_t *ext, size_t n, size_t start,
                        uint64_t max_bytes, size_t max_extents);

#endif
