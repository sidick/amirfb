/*
 * tile_hash.h -- periodic tile-hash scanning of the shadow framebuffer
 * (Phase 3, issue #10).
 *
 * Direct CPU writes into a locked bitmap (p96LockBitMap) are genuinely
 * invisible to a card driver: per ~/src/p96-experiment's own reference
 * implementation of the engine side of this same ABI, p96LockBitMap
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
 * re-hash the framebuffer in fixed-size tiles and diff against the
 * previous pass, independent of whatever the render-vector hooks
 * already reported. This module is the portable, host-testable
 * detection logic only -- deciding when to run it (the server's
 * WaitSelect timeout) and what to do with a changed tile (push a
 * DIRTY_OP_GENERIC dirty_rec) is the m68k-side caller's job.
 */
#ifndef AMIRFB_TILE_HASH_H
#define AMIRFB_TILE_HASH_H

#include "rfb_types.h"

/* Pixels per tile edge. Not profile-tunable yet (see docs/proposal.md's
 * separate emulated/real-hardware tuning profiles, issue #16) -- a single
 * reasonable default for this first pass. */
#define TILE_HASH_TILE_SIZE 32

/* Number of tiles needed to cover a `width`x`height` framebuffer
 * (rounding up for a partial edge tile) -- size the hashes[] array to
 * tiles_across(width) * tiles_down(height) entries. */
uint16_t tile_hash_tiles_across(uint16_t width);
uint16_t tile_hash_tiles_down(uint16_t height);

typedef void (*tile_hash_changed_fn)(void *ctx, uint16_t x, uint16_t y,
                                     uint16_t w, uint16_t h);

/* Scans a 2-bytes/pixel (native big-endian R5G6B5) framebuffer tile by
 * tile, comparing each tile's hash against the caller-owned `hashes`
 * array (tiles_across*tiles_down entries) and updating it in place. For
 * each tile whose hash differs from what was stored, calls on_changed()
 * with that tile's exact rect (clamped at the right/bottom edges when
 * width/height aren't exact multiples of the tile size) and counts it.
 *
 * Pass on_changed == NULL to silently (re-)establish a baseline --
 * hashes[] still gets updated and the changed-tile count still gets
 * returned, just without invoking the callback. Needed once before the
 * first real scan, since a freshly zeroed hashes[] array almost never
 * matches a real framebuffer's tile hashes (the hash of an all-zero tile
 * is not 0 -- FNV-1a's multiplicative step still perturbs the running
 * hash even for zero-valued input bytes), which would otherwise make the
 * very first scan report every tile as "changed" the moment it runs.
 *
 * Never blocks, never allocates -- pure CPU work over the framebuffer,
 * safe to call from the server task on a timer. Returns the number of
 * tiles whose hash actually differed from the previous pass. */
size_t tile_hash_scan(const uint8_t *fb, size_t stride, uint16_t width, uint16_t height,
                      uint32_t *hashes, tile_hash_changed_fn on_changed, void *ctx);

#endif /* AMIRFB_TILE_HASH_H */
