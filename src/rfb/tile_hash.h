/*
 * tile_hash.h -- periodic tile-hash scanning of the shadow framebuffer
 * (Phase 3, issue #10).
 *
 * Direct CPU writes into a locked bitmap (p96LockBitMap) are genuinely
 * invisible to a card driver: per a clean-room reference implementation
 * of the engine side of this same ABI, p96LockBitMap
 * fills the caller's RenderInfo directly from the bitmap's structures
 * and hands back a pointer -- no BoardInfo vector is ever called, so
 * there's no hook a driver could use to even know a lock happened, let
 * alone what was drawn. Confirmed live: opening a Workbench menu renders
 * its dropdown correctly into the shadow buffer, but produces zero
 * records through any of our render-vector hooks (including the one
 * deliberately-unhooked cross-surface blit vector, instrumented and
 * confirmed silent) -- proving this is real, not a missing hook.
 *
 * The only way to catch this is the standard VNC answer: periodically
 * re-hash the framebuffer in fixed-size tiles and compare against the
 * hash of what the client was last sent. The same table tells the server
 * whether an area the render-vector hooks reported really needs sending.
 * This module is the portable, host-testable detection logic only --
 * deciding when to run it and sending the changed tiles is the m68k-side
 * caller's job.
 */
#ifndef AMIRFB_TILE_HASH_H
#define AMIRFB_TILE_HASH_H

#include "rfb_types.h"

/* Pixels per tile edge. Not profile-tunable yet (see docs/proposal.md's
 * separate emulated/real-hardware tuning profiles, issue #16) -- a single
 * reasonable default for this first pass. */
#define TILE_HASH_TILE_SIZE 32

/* A hashes[] entry with no recorded content. No tile ever hashes to it,
 * so the tile's next check always reports a change. */
#define TILE_HASH_UNKNOWN 0u

/* Number of tiles needed to cover a `width`x`height` framebuffer
 * (rounding up for a partial edge tile) -- size the hashes[] array to
 * tiles_across(width) * tiles_down(height) entries. */
uint16_t tile_hash_tiles_across(uint16_t width);
uint16_t tile_hash_tiles_down(uint16_t height);

typedef void (*tile_hash_changed_fn)(void *ctx, uint16_t x, uint16_t y,
                                     uint16_t w, uint16_t h);

/* Scans a framebuffer tile by tile, comparing each tile's hash against
 * the caller-owned `hashes` array (tiles_across*tiles_down entries) and
 * updating it in place. For each tile whose hash differs from what was
 * stored, calls on_changed() with that tile's exact rect (clamped at the
 * right/bottom edges when width/height aren't exact multiples of the
 * tile size) and counts it.
 *
 * `bytespp` is the framebuffer's bytes per pixel (1 = CLUT, 2 = R5G6B5);
 * width/height and the on_changed() rects stay in PIXELS -- bytespp only
 * scales the byte offsets the hash reads. (Before issue #72 this was a
 * hardcoded *2, which read the wrong byte ranges on CLUT screens: tile
 * x-offsets doubled past their real position, so a change in the right
 * half of an 8-bit screen hashed into the wrong tile -- or past the
 * row -- and its dirty rect pointed at the wrong place.)
 *
 * Pass on_changed == NULL to silently (re-)establish a baseline --
 * hashes[] still gets updated and the changed-tile count still gets
 * returned, just without invoking the callback. Needed once before the
 * first real scan, since a freshly zeroed hashes[] array is all
 * TILE_HASH_UNKNOWN, which would otherwise make the very first scan
 * report every tile as "changed" the moment it runs.
 *
 * Never blocks on I/O and never allocates, and since issue #72 the hash
 * is longword-at-a-time shift-add mixing with one multiply per row --
 * roughly an order of magnitude-plus cheaper than the original
 * byte-at-a-time FNV-1a (whose per-byte 32-bit multiply was ~19.5ms per
 * tile / 9.26s per full 800x600 sweep, live-measured under Copperline,
 * issue #66). A full sweep over every pixel still isn't free: prefer
 * tile_hash_scan_chunk() below for anything that runs repeatedly or on a
 * connection's hot path; reserve this full-sweep form for rare, already-
 * disruptive one-off events (e.g. a mode switch, which resends a full
 * frame anyway) where a single synchronous pass is acceptable. Returns
 * the number of tiles whose hash actually differed from the previous
 * pass. */
size_t tile_hash_scan(const uint8_t *fb, size_t stride, uint8_t bytespp,
                      uint16_t width, uint16_t height,
                      uint32_t *hashes, tile_hash_changed_fn on_changed, void *ctx);

/* Resumable/bounded variant of tile_hash_scan(): visits at most max_tiles
 * tiles per call, starting at *cursor (a linear row-major tile index),
 * advancing *cursor as it goes and wrapping back to 0 after the last tile
 * -- so a caller that invokes this once per loop iteration with a small,
 * fixed max_tiles keeps sweeping the whole framebuffer forever, a few
 * tiles at a time, without ever blocking its caller for more than
 * max_tiles worth of hashing.
 *
 * *cursor is caller-owned; initialise to 0 to start from the top-left, or
 * reset to 0 whenever the framebuffer's geometry changes (an old cursor
 * value indexes the previous width's tile grid, which after a resize may
 * land on a nonsensical tile position under the new one -- not a memory
 * safety issue since the index is always recomputed against the current
 * tiles_x/tiles_y and hashes[] is sized for the largest supported mode,
 * just a wasted/misleading chunk until it naturally wraps around).
 *
 * Same semantics as tile_hash_scan() for the tiles it visits (priming via
 * on_changed == NULL, clamped edge tiles, hashes[] updated in place); a
 * width/height of 0 (nothing to scan) leaves *cursor untouched and returns
 * 0. Returns the number of tiles visited THIS call whose hash differed. */
size_t tile_hash_scan_chunk(const uint8_t *fb, size_t stride, uint8_t bytespp,
                            uint16_t width, uint16_t height,
                            uint32_t *hashes, size_t *cursor, size_t max_tiles,
                            tile_hash_changed_fn on_changed, void *ctx);

/* Same check and callbacks as tile_hash_scan(), for just the tiles a rect
 * overlaps. The rect must lie inside the framebuffer; an empty one is a
 * no-op. Tiles are visited in row-major order and callbacks get whole
 * tiles, not the rect. */
size_t tile_hash_check_rect(const uint8_t *fb, size_t stride, uint8_t bytespp,
                            uint16_t width, uint16_t height, uint32_t *hashes,
                            uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                            tile_hash_changed_fn on_changed, void *ctx);

/* Sets every tile a rect overlaps to TILE_HASH_UNKNOWN. */
void tile_hash_forget_rect(uint16_t width, uint32_t *hashes,
                           uint16_t x, uint16_t y, uint16_t w, uint16_t h);

#endif /* AMIRFB_TILE_HASH_H */
