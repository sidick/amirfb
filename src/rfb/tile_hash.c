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

/* Folds one longword (or tail byte) into the hash with shifts and adds
 * only: a mulu.l alone is ~44 cycles on a 68030, more than all of this.
 * The multiply-by-33 (h += h << 5) carries low bits up and the right
 * shift brings high bits back down, so each input bit reaches the whole
 * word within a few longwords.
 *
 * This replaced a plain rotate-by-5-and-xor, which had a blind spot: a
 * flat R5G6B5 row is one repeated 16-bit pattern, and 16 rotations by 5
 * visit every bit offset once, so the row xored itself away. All 65536
 * solid tiles shared two hash values, and a CPU write that turned one
 * flat colour into another could go unnoticed for good. */
#define TILE_HASH_MIX(h, v) do { \
    (h) ^= (v); \
    (h) += (h) << 5; \
    (h) ^= (h) >> 7; \
} while (0)

/* TILE_HASH_MIX over longwords within each row, plus one mixing multiply
 * per row (issue #72): cheap shift/add steps per 4 bytes instead of one
 * multiply per byte.
 *
 * The longword fast path engages per row when the row happens to start
 * 4-byte aligned -- true for every shipped mode (arena base is
 * AllocMem-aligned, all strides and tile byte-offsets are multiples of
 * 4), checked per row rather than assumed so arbitrary host-test
 * geometries and any future odd stride stay correct via the byte tail
 * loop, just slower. Reading framebuffer bytes through uint32_t* is
 * fine here: this is our own memory buffer, not wire-format data (the
 * "never cast structs onto buffers" style rule is about wire parsing --
 * endianness never matters for a hash that only ever compares against
 * itself on the same machine). */
static uint32_t hash_tile(const uint8_t *fb, size_t stride,
                          size_t x_bytes, uint16_t y, size_t row_bytes,
                          uint16_t h)
{
    uint32_t hval = TILE_HASH_SEED;
    const uint8_t *row = fb + (size_t)y * stride + x_bytes;
    uint16_t r;

    for (r = 0; r < h; r++) {
        const uint8_t *p = row;
        size_t n = row_bytes;

        if (((uintptr_t)p & 3u) == 0) {
            const uint32_t *p32 = (const uint32_t *)(const void *)p;
            for (; n >= 4; n -= 4)
                TILE_HASH_MIX(hval, *p32++);
            p = (const uint8_t *)p32;
        }
        for (; n > 0; n--)
            TILE_HASH_MIX(hval, *p++);

        hval *= TILE_HASH_PRIME;
        row += stride;
    }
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
