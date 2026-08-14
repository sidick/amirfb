#include "tile_hash.h"

/* FNV-1a, 32-bit: simple, fast, and adequate for change-detection (not a
 * security context -- collisions just cost a missed-then-caught-next-pass
 * update in the astronomically unlikely case, never data corruption). */
#define FNV_OFFSET_BASIS 2166136261u
#define FNV_PRIME        16777619u

uint16_t tile_hash_tiles_across(uint16_t width)
{
    return (uint16_t)((width + TILE_HASH_TILE_SIZE - 1) / TILE_HASH_TILE_SIZE);
}

uint16_t tile_hash_tiles_down(uint16_t height)
{
    return (uint16_t)((height + TILE_HASH_TILE_SIZE - 1) / TILE_HASH_TILE_SIZE);
}

/* 2 bytes/pixel native format; hashed row by row since a tile's rows
 * aren't contiguous in memory whenever stride exceeds the tile's own row
 * width (i.e. whenever the tile isn't the full screen width). */
static uint32_t hash_tile(const uint8_t *fb, size_t stride,
                         uint16_t x, uint16_t y, uint16_t w, uint16_t h)
{
    uint32_t hval = FNV_OFFSET_BASIS;
    const uint8_t *row = fb + (size_t)y * stride + (size_t)x * 2;
    size_t row_bytes = (size_t)w * 2;
    uint16_t r;

    for (r = 0; r < h; r++) {
        size_t i;
        for (i = 0; i < row_bytes; i++) {
            hval ^= row[i];
            hval *= FNV_PRIME;
        }
        row += stride;
    }
    return hval;
}

/* Hashes the single tile at linear row-major index `idx` (against a grid
 * that's tiles_x wide) and updates hashes[idx] in place; shared by the
 * full-sweep and chunked entry points below so the two can never drift
 * out of sync on edge-clamping or hash-comparison logic. */
static int hash_and_check_one_tile(const uint8_t *fb, size_t stride,
                                   uint16_t width, uint16_t height,
                                   uint16_t tiles_x, size_t idx,
                                   uint32_t *hashes,
                                   tile_hash_changed_fn on_changed, void *ctx)
{
    uint16_t ty = (uint16_t)(idx / tiles_x);
    uint16_t tx = (uint16_t)(idx % tiles_x);
    uint16_t y = (uint16_t)(ty * TILE_HASH_TILE_SIZE);
    uint16_t x = (uint16_t)(tx * TILE_HASH_TILE_SIZE);
    uint16_t h = (uint16_t)TILE_HASH_TILE_SIZE;
    uint16_t w = (uint16_t)TILE_HASH_TILE_SIZE;
    uint32_t newhash;

    if ((uint32_t)y + h > height)
        h = (uint16_t)(height - y);
    if ((uint32_t)x + w > width)
        w = (uint16_t)(width - x);

    newhash = hash_tile(fb, stride, x, y, w, h);
    if (newhash == hashes[idx])
        return 0;
    hashes[idx] = newhash;
    if (on_changed)
        on_changed(ctx, x, y, w, h);
    return 1;
}

size_t tile_hash_scan_chunk(const uint8_t *fb, size_t stride, uint16_t width, uint16_t height,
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
        changed += (size_t)hash_and_check_one_tile(fb, stride, width, height,
                                                    tiles_x, *cursor, hashes,
                                                    on_changed, ctx);
        *cursor += 1;
        if (*cursor >= total)
            *cursor = 0;
    }
    return changed;
}

size_t tile_hash_scan(const uint8_t *fb, size_t stride, uint16_t width, uint16_t height,
                      uint32_t *hashes, tile_hash_changed_fn on_changed, void *ctx)
{
    size_t cursor = 0;
    size_t total = (size_t)tile_hash_tiles_across(width) * tile_hash_tiles_down(height);

    return tile_hash_scan_chunk(fb, stride, width, height, hashes, &cursor, total,
                                on_changed, ctx);
}
