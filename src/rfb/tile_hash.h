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
 * Never blocks on I/O and never allocates, but is NOT cheap: live-measured
 * under Copperline (issue #66), a full 800x600 pass (475 tiles) took 9.26
 * real seconds -- CPU-bound work over every pixel, not a quick scan. Calling
 * this synchronously from a connection's request-handling loop stalls that
 * connection (and, since this server only ever handles one client at a
 * time, the listening socket too) for the full duration. Prefer
 * tile_hash_scan_chunk() below for anything that runs repeatedly or on a
 * connection's hot path; reserve this full-sweep form for rare, already-
 * disruptive one-off events (e.g. a mode switch, which resends a full frame
 * anyway) where a single synchronous pass is acceptable. Returns the number
 * of tiles whose hash actually differed from the previous pass. */
size_t tile_hash_scan(const uint8_t *fb, size_t stride, uint16_t width, uint16_t height,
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
size_t tile_hash_scan_chunk(const uint8_t *fb, size_t stride, uint16_t width, uint16_t height,
                            uint32_t *hashes, size_t *cursor, size_t max_tiles,
                            tile_hash_changed_fn on_changed, void *ctx);

#endif /* AMIRFB_TILE_HASH_H */
