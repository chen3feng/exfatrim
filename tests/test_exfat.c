/* Known-answer unit tests for the portable exFAT parser. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "exfatrim.h"

static int failures = 0;
#define CHECK(cond, msg) do { \
    if (!(cond)) { printf("FAIL: %s (line %d)\n", msg, __LINE__); failures++; } \
    else { printf("ok: %s\n", msg); } \
} while (0)

static void put16(uint8_t *p, uint32_t v) { p[0]=v; p[1]=v>>8; }
static void put32(uint8_t *p, uint32_t v) { for(int i=0;i<4;i++) p[i]=(uint8_t)(v>>(8*i)); }
static void put64(uint8_t *p, uint64_t v) { for(int i=0;i<8;i++) p[i]=(uint8_t)(v>>(8*i)); }

/* Build a sector with sane geometry: 512 B sectors, 8 sectors/cluster,
 * heap at sector 100, 10 clusters, 1 FAT. */
static void make_boot(uint8_t *s, uint32_t clusters, uint32_t heap_off) {
    memset(s, 0, 512);
    memcpy(s + 3, "EXFAT   ", 8);
    put64(s + 64, 0);
    put64(s + 72, heap_off + (uint64_t)clusters * 8);
    put32(s + 80, 24);
    put32(s + 84, 1);
    put32(s + 88, heap_off);
    put32(s + 92, clusters);
    put32(s + 96, 2);
    s[108] = 9;
    s[109] = 3;
    s[110] = 1;
    put16(s + 106, 0);
}

int main(void) {
    uint8_t sec[512];
    ex_boot_t b; char err[256];

    make_boot(sec, 10, 100);
    CHECK(ex_boot_parse(sec, 512, &b, err, sizeof err) == 0, "valid boot parses");
    CHECK(b.bytes_per_sector == 512 && b.sectors_per_cluster == 8, "shifts");
    CHECK(b.cluster_count == 10 && b.cluster_heap_offset == 100, "heap/count");
    CHECK(b.volume_length == 180, "volume length");

    make_boot(sec, 10, 100); sec[3] = 'X';
    CHECK(ex_boot_parse(sec, 512, &b, err, sizeof err) != 0, "bad signature rejected");

    make_boot(sec, 10, 100); put16(sec + 106, 2);
    CHECK(ex_boot_parse(sec, 512, &b, err, sizeof err) != 0, "dirty rejected");
    CHECK(strstr(err, "dirty") != NULL, "dirty error message");

    make_boot(sec, 10, 100); put32(sec + 84, 1); put32(sec + 88, 24);
    CHECK(ex_boot_parse(sec, 512, &b, err, sizeof err) != 0, "FAT overlap rejected");

    make_boot(sec, 10, 100); put64(sec + 72, 150);
    CHECK(ex_boot_parse(sec, 512, &b, err, sizeof err) != 0, "heap beyond volume");

    make_boot(sec, 10, 100); put32(sec + 96, 1);
    CHECK(ex_boot_parse(sec, 512, &b, err, sizeof err) != 0, "root cluster range");

    /* Alignment: byte values chosen so rounding is visible. */
    ex_extent_t in[3] = {
        { 0, 1000 },          /* 4096-align: start 0, end 0 -> dropped */
        { 5000, 20000 },      /* start 8192, end 5000+20000=25000 -> 24576 */
        { 25000, 6000 },      /* start 25000 -> 28672; end 31000 -> 28672 -> dropped */
    };
    ex_extent_t *out = NULL; size_t n = 0;
    CHECK(ex_align_extents(in, 3, 4096, 0, &out, &n) == 0, "align returns");
    CHECK(n == 1 && out[0].offset == 8192 && out[0].length == 24576 - 8192,
          "align known answer: {8192,16384}");
    free(out);

    ex_extent_t in2[2] = { { 0, 4096 }, { 4096, 4096 } };
    CHECK(ex_align_extents(in2, 2, 4096, 0, &out, &n) == 0, "merge returns");
    CHECK(n == 1 && out[0].offset == 0 && out[0].length == 8192,
          "adjacent extents merged");
    free(out);

    ex_extent_t in3[1] = { { 0, 10000 } };
    CHECK(ex_align_extents(in3, 1, 4096, 8192, &out, &n) == 0, "clamp returns");
    CHECK(n == 1 && out[0].length == 8192, "clamped to device size");
    free(out);

    ex_extent_t ch[4] = { {0,100}, {100,200}, {300,400}, {700,50} };
    CHECK(ex_chunk_extents(ch, 4, 0, 500, 8) == 2, "chunk by bytes: 100+200=300, +400>500");
    CHECK(ex_chunk_extents(ch, 4, 0, 700, 8) == 3, "chunk by bytes fits exactly 700");
    CHECK(ex_chunk_extents(ch, 4, 0, 0, 2) == 2, "chunk by count");
    CHECK(ex_chunk_extents(ch, 4, 2, 100, 8) == 1, "chunk always takes one over limit");
    CHECK(ex_chunk_extents(ch, 4, 4, 500, 8) == 0, "chunk at end");

    printf(failures ? "\n%d FAILED\n" : "\nall passed\n", failures);
    return failures ? 1 : 0;
}
