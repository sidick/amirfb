/*
 * Host unit tests for tile-hash scanning (Phase 3, issue #10): tile-count
 * math, priming, exact-multiple and partial-edge-tile change detection.
 * No Amiga, no emulator -- pure data structure logic, run via `make test`.
 */
#include <stdio.h>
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

    n = tile_hash_scan(fb, FB_STRIDE, FB_W, FB_H, hashes, NULL, NULL);
    CHECK(n == 4); /* priming pass: every tile differs from the zeroed baseline */

    /* Re-scanning the same, unchanged buffer: nothing differs now. */
    n = tile_hash_scan(fb, FB_STRIDE, FB_W, FB_H, hashes, NULL, NULL);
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
    tile_hash_scan(fb, FB_STRIDE, FB_W, FB_H, hashes, NULL, NULL); /* prime */

    /* Modify one pixel inside tile (1,0) -- the top-right 32x32 quadrant
     * of a 64x64/2x2-tile framebuffer (x in [32,64), y in [0,32)). */
    set_pixel(fb, 40, 10, 0xBEEF);

    memset(&cap, 0, sizeof(cap));
    n = tile_hash_scan(fb, FB_STRIDE, FB_W, FB_H, hashes, capture_changed, &cap);
    CHECK(n == 1);
    CHECK(cap.count == 1);
    CHECK(cap.x[0] == 32 && cap.y[0] == 0);
    CHECK(cap.w[0] == 32 && cap.h[0] == 32);

    /* Scanning again with nothing further changed: quiet. */
    n = tile_hash_scan(fb, FB_STRIDE, FB_W, FB_H, hashes, NULL, NULL);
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
    tile_hash_scan(fb, FB_STRIDE, FB_W, FB_H, hashes, NULL, NULL);

    set_pixel(fb, 0, 0, 0x1234);    /* tile (0,0) */
    set_pixel(fb, 50, 50, 0x5678);  /* tile (1,1): x,y in [32,64) */

    memset(&cap, 0, sizeof(cap));
    n = tile_hash_scan(fb, FB_STRIDE, FB_W, FB_H, hashes, capture_changed, &cap);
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
    n = tile_hash_scan(fb, EFB_STRIDE, EFB_W, EFB_H, hashes, NULL, NULL);
    CHECK(n == 4); /* priming: 2x2 tiles regardless of the partial edges */

    /* Modify a pixel in the bottom-right (partial, 8x8) tile: x=35,y=35
     * falls in tile (1,1), whose clamped rect should be (32,32,8,8). */
    {
        uint8_t *p = fb + (size_t)35 * EFB_STRIDE + (size_t)35 * 2;
        p[0] ^= 0xFF;
    }

    memset(&cap, 0, sizeof(cap));
    n = tile_hash_scan(fb, EFB_STRIDE, EFB_W, EFB_H, hashes, capture_changed, &cap);
    CHECK(n == 1);
    CHECK(cap.count == 1);
    CHECK(cap.x[0] == 32 && cap.y[0] == 32);
    CHECK(cap.w[0] == 8 && cap.h[0] == 8);
}

int main(void)
{
    test_tile_count_math();
    test_prime_then_no_change();
    test_single_tile_change_detected();
    test_two_tiles_change_both_reported();
    test_partial_edge_tile_clamping();

    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("all tile hash tests passed\n");
    return 0;
}
