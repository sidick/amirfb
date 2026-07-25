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

size_t tile_hash_scan(const uint8_t *fb, size_t stride, uint16_t width, uint16_t height,
                      uint32_t *hashes, tile_hash_changed_fn on_changed, void *ctx)
{
    uint16_t tiles_x = tile_hash_tiles_across(width);
    uint16_t tiles_y = tile_hash_tiles_down(height);
    size_t changed = 0;
    uint16_t ty, tx;

    for (ty = 0; ty < tiles_y; ty++) {
        uint16_t y = (uint16_t)(ty * TILE_HASH_TILE_SIZE);
        uint16_t h = (uint16_t)TILE_HASH_TILE_SIZE;

        if ((uint32_t)y + h > height)
            h = (uint16_t)(height - y);

        for (tx = 0; tx < tiles_x; tx++) {
            uint16_t x = (uint16_t)(tx * TILE_HASH_TILE_SIZE);
            uint16_t w = (uint16_t)TILE_HASH_TILE_SIZE;
            uint32_t newhash;
            size_t idx = (size_t)ty * tiles_x + tx;

            if ((uint32_t)x + w > width)
                w = (uint16_t)(width - x);

            newhash = hash_tile(fb, stride, x, y, w, h);
            if (newhash != hashes[idx]) {
                hashes[idx] = newhash;
                changed++;
                if (on_changed)
                    on_changed(ctx, x, y, w, h);
            }
        }
    }
    return changed;
}
