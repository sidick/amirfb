/*
 * Host unit tests for tile-hash scanning (Phase 3, issue #10): tile-count
 * math, priming, exact-multiple and partial-edge-tile change detection.
 * No Amiga, no emulator -- pure data structure logic, run via `make test`.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/rfb/tile_hash.h"

static int failures;

#define CHECK(cond) do { \
    if (!(cond)) { \
        failures++; \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    } \
} while (0)

static void test_tile_count_math(void)
{
    /* Exact multiples of TILE_HASH_TILE_SIZE (32). */
    CHECK(tile_hash_tiles_across(32) == 1);
    CHECK(tile_hash_tiles_across(64) == 2);
    /* Partial trailing tile. */
    CHECK(tile_hash_tiles_across(33) == 2);
    CHECK(tile_hash_tiles_across(63) == 2);
    /* Our actual fixed geometry: 800x600. */
    CHECK(tile_hash_tiles_across(800) == 25);  /* 800 / 32 exactly */
    CHECK(tile_hash_tiles_down(600) == 19);    /* 600 / 32 = 18.75 -> 19 */
}

struct capture {
    int count;
    uint16_t x[8], y[8], w[8], h[8];
};

static void capture_changed(void *ctx, uint16_t x, uint16_t y, uint16_t w, uint16_t h)
{
    struct capture *c = ctx;
    if (c->count < 8) {
        c->x[c->count] = x; c->y[c->count] = y;
        c->w[c->count] = w; c->h[c->count] = h;
    }
    c->count++;
}

/* 64x64 framebuffer (2x2 tiles exactly, no partial edges) for the
 * straightforward priming/change-detection cases. */
#define FB_W 64
#define FB_H 64
#define FB_STRIDE (FB_W * 2)

static void set_pixel(uint8_t *fb, uint16_t x, uint16_t y, uint16_t v)
{
    uint8_t *p = fb + (size_t)y * FB_STRIDE + (size_t)x * 2;
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void test_prime_then_no_change(void)
{
    uint8_t fb[FB_H * FB_STRIDE];
    uint32_t hashes[4]; /* 2x2 tiles */
    size_t i;
    size_t n;

    /* Non-trivial content so priming against a zeroed hashes[] is
     * meaningful (an all-zero fb would also work per the header's own
     * note that FNV-1a of all-zero bytes isn't 0, but real content is a
     * more honest test). */
    for (i = 0; i < sizeof(fb); i++)
        fb[i] = (uint8_t)(i * 7 + 3);
    memset(hashes, 0, sizeof(hashes));

    n = tile_hash_scan(fb, FB_STRIDE, 2, FB_W, FB_H, hashes, NULL, NULL);
    CHECK(n == 4); /* priming pass: every tile differs from the zeroed baseline */

    /* Re-scanning the same, unchanged buffer: nothing differs now. */
    n = tile_hash_scan(fb, FB_STRIDE, 2, FB_W, FB_H, hashes, NULL, NULL);
    CHECK(n == 0);
}

static void test_single_tile_change_detected(void)
{
    uint8_t fb[FB_H * FB_STRIDE];
    uint32_t hashes[4];
    struct capture cap;
    size_t n;

    memset(fb, 0x42, sizeof(fb));
    memset(hashes, 0, sizeof(hashes));
    tile_hash_scan(fb, FB_STRIDE, 2, FB_W, FB_H, hashes, NULL, NULL); /* prime */

    /* Modify one pixel inside tile (1,0) -- the top-right 32x32 quadrant
     * of a 64x64/2x2-tile framebuffer (x in [32,64), y in [0,32)). */
    set_pixel(fb, 40, 10, 0xBEEF);

    memset(&cap, 0, sizeof(cap));
    n = tile_hash_scan(fb, FB_STRIDE, 2, FB_W, FB_H, hashes, capture_changed, &cap);
    CHECK(n == 1);
    CHECK(cap.count == 1);
    CHECK(cap.x[0] == 32 && cap.y[0] == 0);
    CHECK(cap.w[0] == 32 && cap.h[0] == 32);

    /* Scanning again with nothing further changed: quiet. */
    n = tile_hash_scan(fb, FB_STRIDE, 2, FB_W, FB_H, hashes, NULL, NULL);
    CHECK(n == 0);
}

static void test_two_tiles_change_both_reported(void)
{
    uint8_t fb[FB_H * FB_STRIDE];
    uint32_t hashes[4];
    struct capture cap;
    size_t n;
    int saw_00 = 0, saw_11 = 0;

    memset(fb, 0x11, sizeof(fb));
    memset(hashes, 0, sizeof(hashes));
    tile_hash_scan(fb, FB_STRIDE, 2, FB_W, FB_H, hashes, NULL, NULL);

    set_pixel(fb, 0, 0, 0x1234);    /* tile (0,0) */
    set_pixel(fb, 50, 50, 0x5678);  /* tile (1,1): x,y in [32,64) */

    memset(&cap, 0, sizeof(cap));
    n = tile_hash_scan(fb, FB_STRIDE, 2, FB_W, FB_H, hashes, capture_changed, &cap);
    CHECK(n == 2);
    CHECK(cap.count == 2);
    {
        int i;
        for (i = 0; i < cap.count; i++) {
            if (cap.x[i] == 0 && cap.y[i] == 0) saw_00 = 1;
            if (cap.x[i] == 32 && cap.y[i] == 32) saw_11 = 1;
        }
    }
    CHECK(saw_00 && saw_11);
}

/* 40x40 framebuffer: 2x2 tiles, but the last row/column is only 8px (not
 * a full 32) -- exercises the clamped-edge-tile path specifically. */
#define EFB_W 40
#define EFB_H 40
#define EFB_STRIDE (EFB_W * 2)

static void test_partial_edge_tile_clamping(void)
{
    uint8_t fb[EFB_H * EFB_STRIDE];
    uint32_t hashes[4];
    struct capture cap;
    size_t n;

    memset(fb, 0x77, sizeof(fb));
    memset(hashes, 0, sizeof(hashes));
    n = tile_hash_scan(fb, EFB_STRIDE, 2, EFB_W, EFB_H, hashes, NULL, NULL);
    CHECK(n == 4); /* priming: 2x2 tiles regardless of the partial edges */

    /* Modify a pixel in the bottom-right (partial, 8x8) tile: x=35,y=35
     * falls in tile (1,1), whose clamped rect should be (32,32,8,8). */
    {
        uint8_t *p = fb + (size_t)35 * EFB_STRIDE + (size_t)35 * 2;
        p[0] ^= 0xFF;
    }

    memset(&cap, 0, sizeof(cap));
    n = tile_hash_scan(fb, EFB_STRIDE, 2, EFB_W, EFB_H, hashes, capture_changed, &cap);
    CHECK(n == 1);
    CHECK(cap.count == 1);
    CHECK(cap.x[0] == 32 && cap.y[0] == 32);
    CHECK(cap.w[0] == 8 && cap.h[0] == 8);
}

/* Chunked scanning over the whole 64x64/2x2-tile framebuffer, one tile at
 * a time, must visit every tile exactly once per full sweep (same total
 * coverage as tile_hash_scan()) and then wrap the cursor back to 0. */
static void test_chunk_covers_all_tiles_then_wraps(void)
{
    uint8_t fb[FB_H * FB_STRIDE];
    uint32_t hashes[4];
    size_t cursor = 0;
    size_t i, total_changed = 0;

    for (i = 0; i < sizeof(fb); i++)
        fb[i] = (uint8_t)(i * 13 + 1);
    memset(hashes, 0, sizeof(hashes));

    /* 4 tiles total; one chunk call per tile. */
    for (i = 0; i < 4; i++)
        total_changed += tile_hash_scan_chunk(fb, FB_STRIDE, 2, FB_W, FB_H,
                                              hashes, &cursor, 1, NULL, NULL);
    CHECK(total_changed == 4); /* priming: every tile differs from zeroed baseline */
    CHECK(cursor == 0);        /* wrapped back after the 4th tile */

    /* A full second sweep over the now-primed hashes finds nothing new. */
    total_changed = 0;
    for (i = 0; i < 4; i++)
        total_changed += tile_hash_scan_chunk(fb, FB_STRIDE, 2, FB_W, FB_H,
                                              hashes, &cursor, 1, NULL, NULL);
    CHECK(total_changed == 0);
    CHECK(cursor == 0);
}

/* A single chunk call with max_tiles >= the whole grid behaves exactly
 * like tile_hash_scan() -- this is in fact how tile_hash_scan() is now
 * implemented, so this doubles as a regression check for that. */
static void test_large_chunk_equals_full_scan(void)
{
    uint8_t fb[FB_H * FB_STRIDE];
    uint32_t hashes_full[4], hashes_chunked[4];
    size_t cursor = 0;
    size_t n_full, n_chunked;
    size_t i;

    for (i = 0; i < sizeof(fb); i++)
        fb[i] = (uint8_t)(i * 5 + 2);
    memset(hashes_full, 0, sizeof(hashes_full));
    memset(hashes_chunked, 0, sizeof(hashes_chunked));

    n_full = tile_hash_scan(fb, FB_STRIDE, 2, FB_W, FB_H, hashes_full, NULL, NULL);
    n_chunked = tile_hash_scan_chunk(fb, FB_STRIDE, 2, FB_W, FB_H, hashes_chunked,
                                     &cursor, 4, NULL, NULL);
    CHECK(n_full == n_chunked);
    CHECK(memcmp(hashes_full, hashes_chunked, sizeof(hashes_full)) == 0);
}

/* A chunk call bigger than the remaining tiles clamps to what's actually
 * there instead of reading past the grid or looping forever. */
static void test_chunk_larger_than_remaining_tiles(void)
{
    uint8_t fb[FB_H * FB_STRIDE];
    uint32_t hashes[4];
    size_t cursor = 0;
    size_t n;

    memset(fb, 0x99, sizeof(fb));
    memset(hashes, 0, sizeof(hashes));

    n = tile_hash_scan_chunk(fb, FB_STRIDE, 2, FB_W, FB_H, hashes, &cursor, 100, NULL, NULL);
    CHECK(n == 4);
    CHECK(cursor == 0);
}

/* Zero-size framebuffer (no active mode yet): a no-op, not a crash or an
 * infinite loop, and the cursor is left exactly as the caller passed it. */
static void test_chunk_zero_geometry_is_noop(void)
{
    uint32_t hashes[1];
    size_t cursor = 7;
    size_t n = tile_hash_scan_chunk(NULL, 0, 2, 0, 0, hashes, &cursor, 10, NULL, NULL);
    CHECK(n == 0);
    CHECK(cursor == 7);
}

/* issue #72: 1-byte/pixel CLUT framebuffer -- a change in the RIGHT half
 * of the screen must be attributed to its own tile. The pre-#72 code
 * hardcoded 2-bytes/pixel offsets (x*2), so on a CLUT screen a tile's
 * hash actually read the bytes at double its real x position: tile (1,y)
 * of a 64px-wide 8-bit screen hashed bytes [64,128) of each row -- past
 * the 64-byte row, i.e. the NEXT row's left half -- and a change at
 * x in [32,64) was reported on the wrong tile (or not at all). */
static void test_clut_bytespp_right_half_change(void)
{
    uint8_t fb[FB_H * FB_W];   /* 1 byte/pixel: stride == width */
    uint32_t hashes[4];
    struct capture cap;
    size_t n;

    memset(fb, 0x33, sizeof(fb));
    memset(hashes, 0, sizeof(hashes));
    tile_hash_scan(fb, FB_W, 1, FB_W, FB_H, hashes, NULL, NULL); /* prime */

    /* One pen index changed in tile (1,0): x=40,y=10. */
    fb[(size_t)10 * FB_W + 40] ^= 0xFF;

    memset(&cap, 0, sizeof(cap));
    n = tile_hash_scan(fb, FB_W, 1, FB_W, FB_H, hashes, capture_changed, &cap);
    CHECK(n == 1);
    CHECK(cap.count == 1);
    CHECK(cap.x[0] == 32 && cap.y[0] == 0);
    CHECK(cap.w[0] == 32 && cap.h[0] == 32);
}

/* issue #72: geometry that defeats the longword fast path -- a 39px-wide
 * 1-byte/pixel framebuffer has odd row starts and a 7-byte-wide edge
 * tile, forcing the per-row alignment check and byte tail loop through
 * every combination. Detection must be exactly as precise as the aligned
 * path's. */
static void test_unaligned_and_tail_bytes(void)
{
    enum { UW = 39, UH = 40 };
    uint8_t fb[UH * UW];
    uint32_t hashes[4]; /* 2x2 tiles: 32+7 wide, 32+8 tall */
    struct capture cap;
    size_t n;

    memset(fb, 0x5C, sizeof(fb));
    memset(hashes, 0, sizeof(hashes));
    n = tile_hash_scan(fb, UW, 1, UW, UH, hashes, NULL, NULL);
    CHECK(n == 4);

    /* Change the very last pixel: tile (1,1), clamped rect (32,32,7,8). */
    fb[(size_t)(UH - 1) * UW + (UW - 1)] ^= 0x01;

    memset(&cap, 0, sizeof(cap));
    n = tile_hash_scan(fb, UW, 1, UW, UH, hashes, capture_changed, &cap);
    CHECK(n == 1);
    CHECK(cap.count == 1);
    CHECK(cap.x[0] == 32 && cap.y[0] == 32);
    CHECK(cap.w[0] == 7 && cap.h[0] == 8);

    n = tile_hash_scan(fb, UW, 1, UW, UH, hashes, NULL, NULL);
    CHECK(n == 0);
}

/* A tile that goes from one flat colour to another must always be
 * noticed. The first longword hash (issue #72) only rotated by 5 and
 * xored: over the 16 longwords of an R5G6B5 row that visits every bit
 * offset once, so a flat row cancelled itself out and all 65536 solid
 * tiles shared two hash values. Each colour is checked
 * against the previous one, the comparison the scan really makes. */
static void test_solid_colour_changes_detected(void)
{
    static uint8_t fb[32 * 32 * 2];
    uint32_t hashes[1] = { 0 };
    uint32_t c;
    size_t i;
    int missed = 0;

    tile_hash_scan(fb, 64, 2, 32, 32, hashes, NULL, NULL);
    for (c = 1; c < 65536; c++) {
        for (i = 0; i < sizeof(fb); i += 2) {
            fb[i] = (uint8_t)(c >> 8);
            fb[i + 1] = (uint8_t)c;
        }
        missed += tile_hash_scan(fb, 64, 2, 32, 32, hashes, NULL, NULL) != 1;
    }
    CHECK(missed == 0);

    /* Same for every pen of a CLUT tile. */
    memset(fb, 0, sizeof(fb));
    tile_hash_scan(fb, 32, 1, 32, 32, hashes, NULL, NULL);
    missed = 0;
    for (c = 1; c < 256; c++) {
        memset(fb, (int)c, sizeof(fb));
        missed += tile_hash_scan(fb, 32, 1, 32, 32, hashes, NULL, NULL) != 1;
    }
    CHECK(missed == 0);
}

/* Only the tiles a rect touches are checked, whole tiles are reported,
 * and everything else keeps its old hash. */
static void test_check_rect(void)
{
    static uint8_t fb[FB_H * FB_STRIDE];
    uint32_t hashes[4];
    struct capture cap;
    size_t n;

    memset(fb, 0x21, sizeof(fb));
    memset(hashes, 0, sizeof(hashes));
    tile_hash_scan(fb, FB_STRIDE, 2, FB_W, FB_H, hashes, NULL, NULL);

    set_pixel(fb, 5, 5, 0x1234);    /* tile (0,0) */
    set_pixel(fb, 40, 5, 0x1234);   /* tile (1,0) */
    set_pixel(fb, 5, 40, 0x1234);   /* tile (0,1) */

    /* Ends exactly on the tile boundary: tile (1,0) is not touched. */
    memset(&cap, 0, sizeof(cap));
    n = tile_hash_check_rect(fb, FB_STRIDE, 2, FB_W, FB_H, hashes,
                             30, 0, 2, 32, capture_changed, &cap);
    CHECK(n == 1 && cap.count == 1);
    CHECK(cap.x[0] == 0 && cap.y[0] == 0 && cap.w[0] == 32 && cap.h[0] == 32);

    /* One pixel in each of the four tiles; (0,0) is already recorded. */
    memset(&cap, 0, sizeof(cap));
    n = tile_hash_check_rect(fb, FB_STRIDE, 2, FB_W, FB_H, hashes,
                             31, 31, 2, 2, capture_changed, &cap);
    CHECK(n == 2 && cap.count == 2);
    CHECK(cap.x[0] == 32 && cap.y[0] == 0);
    CHECK(cap.x[1] == 0 && cap.y[1] == 32);

    CHECK(tile_hash_check_rect(fb, FB_STRIDE, 2, FB_W, FB_H, hashes,
                               0, 0, FB_W, FB_H, NULL, NULL) == 0);
    set_pixel(fb, 5, 5, 0x4321);
    CHECK(tile_hash_check_rect(fb, FB_STRIDE, 2, FB_W, FB_H, hashes,
                               0, 0, 0, 5, NULL, NULL) == 0);
}

/* Forgotten tiles report a change even though their content is the same. */
static void test_forget_rect(void)
{
    static uint8_t fb[FB_H * FB_STRIDE];
    uint32_t hashes[4];
    struct capture cap;

    memset(hashes, 0, sizeof(hashes));
    tile_hash_scan(fb, FB_STRIDE, 2, FB_W, FB_H, hashes, NULL, NULL);
    CHECK(hashes[0] != TILE_HASH_UNKNOWN);

    tile_hash_forget_rect(FB_W, hashes, 32, 31, 1, 2);
    CHECK(hashes[0] != TILE_HASH_UNKNOWN && hashes[2] != TILE_HASH_UNKNOWN);
    memset(&cap, 0, sizeof(cap));
    CHECK(tile_hash_scan(fb, FB_STRIDE, 2, FB_W, FB_H, hashes,
                         capture_changed, &cap) == 2);
    CHECK(cap.x[0] == 32 && cap.y[0] == 0);
    CHECK(cap.x[1] == 32 && cap.y[1] == 32);
}

static int compare_hashes(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;

    return x < y ? -1 : x > y;
}

static size_t count_collisions(uint32_t *seen, size_t n)
{
    size_t i, same = 0;

    qsort(seen, n, sizeof(*seen), compare_hashes);
    for (i = 1; i < n; i++)
        same += seen[i] == seen[i - 1];
    return same;
}

/* Two contents with one hash is a change the scan can miss for good, so
 * the kinds of content a desktop is made of must not collide more than
 * chance would (n*n / 2^33). A simpler mix has failed each of these: a
 * rotate and xor on flat colours, and two accumulators joined by xor on
 * patterns. */
static void test_no_structured_collisions(void)
{
    static uint16_t px[32 * 32];
    static uint32_t seen[65536];
    uint8_t *fb = (uint8_t *)px;
    size_t n;
    uint32_t v;
    int i;

    /* Every flat colour. */
    for (v = 0; v < 65536; v++) {
        for (i = 0; i < 32 * 32; i++)
            px[i] = (uint16_t)v;
        seen[v] = 0;
        tile_hash_scan(fb, 64, 2, 32, 32, &seen[v], NULL, NULL);
    }
    CHECK(count_collisions(seen, 65536) <= 2);

    /* A checkerboard of black and every colour. */
    for (v = 1; v < 65536; v++) {
        for (i = 0; i < 32 * 32; i++)
            px[i] = ((i ^ (i >> 5)) & 1) ? (uint16_t)v : 0;
        seen[v] = 0;
        tile_hash_scan(fb, 64, 2, 32, 32, &seen[v], NULL, NULL);
    }
    CHECK(count_collisions(seen + 1, 65535) <= 4);

    /* One full-height bar at every position and width, and the same bars
     * lying down: moves that keep the tile's content but not its place. */
    n = 0;
    for (v = 0; v < 2 * 32 * 32; v++) {
        int at = (int)(v / 2 % 32), len = 1 + (int)(v / 64);

        if (at + len > 32)
            continue;
        for (i = 0; i < 32 * 32; i++) {
            int k = (v & 1) ? i % 32 : i / 32;
            px[i] = (k >= at && k < at + len) ? 0xFFFF : 0x0000;
        }
        seen[n] = 0;
        tile_hash_scan(fb, 64, 2, 32, 32, &seen[n++], NULL, NULL);
    }
    CHECK(count_collisions(seen, n) == 1);  /* the full tile, both ways up */
}

int main(void)
{
    test_tile_count_math();
    test_prime_then_no_change();
    test_single_tile_change_detected();
    test_two_tiles_change_both_reported();
    test_partial_edge_tile_clamping();
    test_chunk_covers_all_tiles_then_wraps();
    test_large_chunk_equals_full_scan();
    test_chunk_larger_than_remaining_tiles();
    test_chunk_zero_geometry_is_noop();
    test_clut_bytespp_right_half_change();
    test_unaligned_and_tail_bytes();
    test_solid_colour_changes_detected();
    test_no_structured_collisions();
    test_check_rect();
    test_forget_rect();

    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("all tile hash tests passed\n");
    return 0;
}
