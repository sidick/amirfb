#include "tile_hash.h"

/* Hash constants kept from the original FNV-1a implementation (the seed
 * so an all-zero tile still hashes nonzero against a zeroed baseline --
 * see the header's priming note -- and the prime for the per-ROW mixing
 * multiply below). The per-BYTE multiply that made FNV-1a proper is gone
 * (issue #72): on a 68030 `mulu.l` is ~44 cycles, and one per byte made
 * this loop -- the driver's permanent background load -- cost 50+
 * cycles/byte (live-measured under Copperline at ~19.5ms per 32x32x2
 * tile, seconds per full sweep). Change detection doesn't need FNV's
 * avalanche quality; it needs "any byte changed => hash almost certainly
 * changed", cheap. */
#define TILE_HASH_SEED  2166136261u
#define TILE_HASH_PRIME 16777619u

uint16_t tile_hash_tiles_across(uint16_t width)
{
    return (uint16_t)((width + TILE_HASH_TILE_SIZE - 1) / TILE_HASH_TILE_SIZE);
}

uint16_t tile_hash_tiles_down(uint16_t height)
{
    return (uint16_t)((height + TILE_HASH_TILE_SIZE - 1) / TILE_HASH_TILE_SIZE);
}

/* Folds one longword (or tail byte) into the two running values: an add
 * and a rotate into h, and h's sum into g. A mulu.l alone is ~44 cycles on
 * a 68030; this is 13, including the fetch.
 *
 * Neither value is enough alone. A flat R5G6B5 row is one repeated 16-bit
 * pattern, and 16 rotations by 5 visit every bit offset once, so rotating
 * alone cancels the row out: an earlier rotate-and-xor hash gave all 65536
 * solid tiles two values between them, and a CPU write that turned one
 * flat colour into another could go unnoticed for good. Summing every
 * intermediate h keeps what the rotation cancels. The adds matter too:
 * with an xor into h instead, colours still collide by the thousand. */
#define TILE_HASH_MIX(h, g, v) do { \
    (h) += (v); \
    (h) = ((h) << 5) | ((h) >> 27); \
    (g) += (h); \
} while (0)

/* TILE_HASH_MIX over the 8 longwords at p, which it advances. GCC reorders
 * the C version's adds into extra registers and moves, taking about a
 * quarter longer on a 68030, in the driver's permanent background load.
 * Eight steps is where unrolling stops paying: the loop has to stay small
 * in a 256-byte instruction cache. */
#ifdef __m68k__
#define TILE_HASH_STEP "add.l (%0)+,%1\n\trol.l #5,%1\n\tadd.l %1,%2\n\t"
#define TILE_HASH_MIX8(h, g, p) \
    __asm__(TILE_HASH_STEP TILE_HASH_STEP TILE_HASH_STEP TILE_HASH_STEP \
            TILE_HASH_STEP TILE_HASH_STEP TILE_HASH_STEP TILE_HASH_STEP \
            : "+a" (p), "+d" (h), "+d" (g) : : "cc", "memory")
#else
#define TILE_HASH_MIX8(h, g, p) do { \
    int step; \
    for (step = 0; step < 8; step++) \
        TILE_HASH_MIX(h, g, *(p)++); \
} while (0)
#endif

/* hash_tile for longword-aligned rows of `blocks` whole 8-longword blocks,
 * `skip` bytes apart: every full-width tile, so nearly all of the scan.
 *
 * Reading framebuffer bytes through uint32_t* is fine here: this is our
 * own memory buffer, not wire-format data (the "never cast structs onto
 * buffers" style rule is about wire parsing -- endianness never matters
 * for a hash that only ever compares against itself on the same
 * machine). */
static uint32_t hash_blocks(const uint8_t *row, size_t skip, uint16_t blocks,
                            uint16_t h)
{
    uint32_t hval = TILE_HASH_SEED;
    uint32_t sum = 0;

    do {
        const uint32_t *p = (const uint32_t *)(const void *)row;
        uint16_t n = blocks;

        do {
            TILE_HASH_MIX8(hval, sum, p);
        } while (--n);

        hval = (hval ^ sum) * TILE_HASH_PRIME;
        row = (const uint8_t *)p + skip;
    } while (--h);
    return hval + sum;
}

/* TILE_HASH_MIX over each row, plus one mixing multiply per row (issue
 * #72), which also feeds the sum back into h so that a row's place in the
 * tile counts. Rows that hash_blocks can't take -- right-edge tiles, and
 * geometries no shipped mode has (their arena base, strides and tile
 * offsets are all multiples of 4) -- go in smaller steps, just slower. */
static uint32_t hash_tile(const uint8_t *fb, size_t stride,
                          size_t x_bytes, uint16_t y, size_t row_bytes,
                          uint16_t h)
{
    uint32_t hval = TILE_HASH_SEED;
    uint32_t sum = 0;
    const uint8_t *row = fb + (size_t)y * stride + x_bytes;
    uint16_t r;

    if ((((uintptr_t)row | stride) & 3u) == 0 && (row_bytes & 31u) == 0) {
        hval = hash_blocks(row, stride - row_bytes, (uint16_t)(row_bytes / 32), h);
        return hval != TILE_HASH_UNKNOWN ? hval : 1u;
    }

    for (r = 0; r < h; r++) {
        const uint8_t *p = row;
        const uint8_t *end = row + row_bytes;

        if (((uintptr_t)p & 3u) == 0) {
            for (; end - p >= 4; p += 4)
                TILE_HASH_MIX(hval, sum, *(const uint32_t *)(const void *)p);
        }
        while (p != end)
            TILE_HASH_MIX(hval, sum, *p++);

        hval = (hval ^ sum) * TILE_HASH_PRIME;
        row += stride;
    }
    hval += sum;
    /* TILE_HASH_UNKNOWN means "no content recorded". */
    return hval != TILE_HASH_UNKNOWN ? hval : 1u;
}

/* Hashes tile (tx, ty) and updates its entry in place; shared by every
 * entry point below so they can never drift out of sync on edge-clamping
 * or hash-comparison logic. */
static int hash_and_check_one_tile(const uint8_t *fb, size_t stride,
                                   uint8_t bytespp,
                                   uint16_t width, uint16_t height,
                                   uint16_t tiles_x, uint16_t tx, uint16_t ty,
                                   uint32_t *hashes,
                                   tile_hash_changed_fn on_changed, void *ctx)
{
    size_t idx = (size_t)ty * tiles_x + tx;
    uint16_t y = (uint16_t)(ty * TILE_HASH_TILE_SIZE);
    uint16_t x = (uint16_t)(tx * TILE_HASH_TILE_SIZE);
    uint16_t h = (uint16_t)TILE_HASH_TILE_SIZE;
    uint16_t w = (uint16_t)TILE_HASH_TILE_SIZE;
    uint32_t newhash;

    if ((uint32_t)y + h > height)
        h = (uint16_t)(height - y);
    if ((uint32_t)x + w > width)
        w = (uint16_t)(width - x);

    newhash = hash_tile(fb, stride, (size_t)x * bytespp, y,
                        (size_t)w * bytespp, h);
    if (newhash == hashes[idx])
        return 0;
    hashes[idx] = newhash;
    if (on_changed)
        on_changed(ctx, x, y, w, h);
    return 1;
}

size_t tile_hash_scan_chunk(const uint8_t *fb, size_t stride, uint8_t bytespp,
                            uint16_t width, uint16_t height,
                            uint32_t *hashes, size_t *cursor, size_t max_tiles,
                            tile_hash_changed_fn on_changed, void *ctx)
{
    uint16_t tiles_x = tile_hash_tiles_across(width);
    uint16_t tiles_y = tile_hash_tiles_down(height);
    size_t total = (size_t)tiles_x * tiles_y;
    size_t changed = 0;
    size_t visited;

    if (total == 0)
        return 0;
    if (*cursor >= total)
        *cursor = 0;

    for (visited = 0; visited < max_tiles && visited < total; visited++) {
        changed += (size_t)hash_and_check_one_tile(fb, stride, bytespp,
                                                    width, height,
                                                    tiles_x,
                                                    (uint16_t)(*cursor % tiles_x),
                                                    (uint16_t)(*cursor / tiles_x),
                                                    hashes, on_changed, ctx);
        *cursor += 1;
        if (*cursor >= total)
            *cursor = 0;
    }
    return changed;
}

size_t tile_hash_scan(const uint8_t *fb, size_t stride, uint8_t bytespp,
                      uint16_t width, uint16_t height,
                      uint32_t *hashes, tile_hash_changed_fn on_changed, void *ctx)
{
    size_t cursor = 0;
    size_t total = (size_t)tile_hash_tiles_across(width) * tile_hash_tiles_down(height);

    return tile_hash_scan_chunk(fb, stride, bytespp, width, height, hashes,
                                &cursor, total, on_changed, ctx);
}

size_t tile_hash_check_rect(const uint8_t *fb, size_t stride, uint8_t bytespp,
                            uint16_t width, uint16_t height, uint32_t *hashes,
                            uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                            tile_hash_changed_fn on_changed, void *ctx)
{
    uint16_t tiles_x = tile_hash_tiles_across(width);
    size_t changed = 0;
    uint16_t tx0, tx1, ty, ty1, tx;

    if (w == 0 || h == 0)
        return 0;
    tx0 = (uint16_t)(x / TILE_HASH_TILE_SIZE);
    tx1 = (uint16_t)((x + w - 1) / TILE_HASH_TILE_SIZE);
    ty1 = (uint16_t)((y + h - 1) / TILE_HASH_TILE_SIZE);

    for (ty = (uint16_t)(y / TILE_HASH_TILE_SIZE); ty <= ty1; ty++)
        for (tx = tx0; tx <= tx1; tx++)
            changed += (size_t)hash_and_check_one_tile(fb, stride, bytespp,
                                                       width, height, tiles_x,
                                                       tx, ty, hashes,
                                                       on_changed, ctx);
    return changed;
}

void tile_hash_forget_rect(uint16_t width, uint32_t *hashes,
                           uint16_t x, uint16_t y, uint16_t w, uint16_t h)
{
    uint16_t tiles_x = tile_hash_tiles_across(width);
    uint16_t tx0, tx1, ty, ty1, tx;

    if (w == 0 || h == 0)
        return;
    tx0 = (uint16_t)(x / TILE_HASH_TILE_SIZE);
    tx1 = (uint16_t)((x + w - 1) / TILE_HASH_TILE_SIZE);
    ty1 = (uint16_t)((y + h - 1) / TILE_HASH_TILE_SIZE);

    for (ty = (uint16_t)(y / TILE_HASH_TILE_SIZE); ty <= ty1; ty++)
        for (tx = tx0; tx <= tx1; tx++)
            hashes[(size_t)ty * tiles_x + tx] = TILE_HASH_UNKNOWN;
}
