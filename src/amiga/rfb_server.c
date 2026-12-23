/*
 * rfb_server.c -- Phase 1 RFB server process for amirfb.card.
 *
 * See rfb_server.h. Bridges the portable, transport-agnostic RFB core
 * (src/rfb/) onto bsdsocket.library: one client at a time, always a
 * full-frame Raw update on any FramebufferUpdateRequest. Networking
 * pattern (opportunistic OpenLibrary, dotted-quad/hostname handling
 * where relevant) follows ~/src/amiauth/src/amiga/sntp.c.
 *
 * DOSBase is opened once in amirfb_card.c's InitCard (needed there for
 * CreateNewProcTagList) and shared via the library's data segment, same
 * as SysBase -- this process and InitCard's caller run the same
 * resident code, so no re-opening is needed here.
 */
#include <exec/types.h>
#include <exec/execbase.h>
#include <exec/io.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <dos/dos.h>
#include <proto/socket.h>
#include <proto/intuition.h>
#include <proto/keymap.h>
#include <clib/debug_protos.h>
#include <intuition/intuitionbase.h>
#include <devices/input.h>
#include <devices/inputevent.h>
#include <devices/clipboard.h>

#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>

#include <string.h>

#include "rfb_server.h"
#include "../card/amirfb_card.h"
#include "../rfb/rfb_types.h"
#include "../rfb/rfb_proto.h"
#include "../rfb/rfb_pixfmt.h"
#include "../rfb/rfb_encode.h"
#include "../rfb/rfb_splash.h"
#include "../rfb/rfb_session.h"
#include "../rfb/dirty_queue.h"
#include "../rfb/tile_hash.h"

extern struct ExecBase *SysBase;
/* DOSBase: declared extern by <proto/dos.h> itself, opened once in
 * amirfb_card.c's InitCard, shared via this resident data segment.
 *
 * SocketBase: <proto/bsdsocket.h> (via <proto/socket.h>) also only
 * extern-declares this -- its inline call macros for socket()/bind()/
 * send()/etc. reference the file-scope global by that exact name, so it
 * must be a real definition here, not a local variable inside
 * AmirfbServerTask (a local of the same name would silently NOT be what
 * those macros read, leaving the real global undefined at link time). */
struct Library *SocketBase;

/* IntuitionBase: same story as DOSBase/SocketBase above -- <proto/intuition.h>
 * only extern-declares it. Opened once in AmirfbServerTask, used to read
 * the current pointer position (IntuitionBase->MouseX/Y, screen-independent
 * and absolute across the whole View -- no version gate, present since the
 * earliest Intuition) as the reference point for injected relative deltas. */
struct IntuitionBase *IntuitionBase;

/* KeymapBase: same story again -- <proto/keymap.h> only extern-declares
 * it; MapANSI()'s inline call macro reads this exact global. Opened
 * once in AmirfbServerTask, used by the keyboard "automatic layer"
 * (issue #8) to invert a printable character through the active Amiga
 * keymap into the rawkey+qualifier combo that produces it. */
struct Library *KeymapBase;

/* The real RFB port is g_amirfb_rfb_port (amirfb_card.h/.c) -- read once
 * at InitCard from the monitor icon's PORT= tooltype, defaulting to
 * AMIRFB_RFB_PORT_DEFAULT (5900). See that declaration's comment for why
 * this is runtime-configurable at all (issue #66: live-testing under
 * Copperline/amiberry needs a different port to avoid colliding with a
 * real VNC/Screen Sharing server already on the host). */

/* issue #42: bsdsocket.library open retries INDEFINITELY, not for a fixed
 * budget. A real TCP stack (Roadshow/AmiTCP/Miami) is very often brought
 * up manually or late in the startup-sequence -- minutes after the driver
 * spawns this process, not seconds -- and a headless machine has no way
 * to signal "try again", so a bounded budget that gave up and exited the
 * process (the old 30x1s behaviour) meant a full reboot to recover. This
 * process is designed to run for the machine's whole lifetime anyway (it
 * pins the library open and its accept loop never exits), so waiting
 * indefinitely for the stack fits that contract rather than fighting it.
 *
 * Backoff: start at 1s, double up to a AMIRFB_BSDSOCKET_RETRY_MAX_TICKS
 * cap, so a stack that appears quickly is picked up within ~1s but a
 * machine that simply never gets networking isn't spinning OpenLibrary
 * every second forever. A serial line is logged once per escalation
 * (KPrintF) so `it's waiting for the stack` is diagnosable, without
 * spamming every retry. */
#define AMIRFB_BSDSOCKET_RETRY_MIN_TICKS  50    /* 1s (TICKS_PER_SECOND) */
#define AMIRFB_BSDSOCKET_RETRY_MAX_TICKS  1500  /* 30s cap */

/* g_framebuffer, g_dirty_queue and g_tile_hashes (below) are plain
 * globals rather than bi->CardData fields -- deliberate, not an
 * oversight: see the comment at g_amirfb_password's declaration in
 * src/card/amirfb_card.c for the full reasoning (issue #52). */
/* issue #63: g_framebuffer is now the ARENA base (default + bounds-clamp
 * reference), no longer necessarily what gets served -- the displayed
 * screen's actual base is g_amirfb_active_fb (SetPanning-tracked, see
 * amirfb_card.h) and every connection snapshots it into c->fb_base via
 * amirfb_snapshot_base() below. */
static UBYTE *g_framebuffer;
static ULONG g_framebuffer_size;

void AmirfbServerSetFramebuffer(UBYTE *framebuffer, ULONG size)
{
    g_framebuffer = framebuffer;
    g_framebuffer_size = size;
}

/* Snapshot the SetPanning-published displayed-screen base, clamped for
 * memory safety: during the (new-geometry, old-base) window inside one
 * activation sequence -- SetGC has fired, SetPanning hasn't yet -- the
 * pair can transiently disagree, and a base near the arena's end read
 * against a larger new geometry could walk past the allocation. Fall
 * back to the arena base whenever the whole w*h*bpp frame doesn't fit
 * (always safe: AMIRFB_ARENA_MIN_SIZE >= the largest mode, see
 * amirfb_card.h's compile-time assert). Content may be transiently wrong
 * for one frame either way; the trailing SetPanning trips the
 * base-change path in amirfb_handle_mode_switch within one serve-loop
 * iteration and a correct full frame follows. */
static const uint8_t *amirfb_snapshot_base(uint16_t w, uint16_t h, uint8_t bpp)
{
    UBYTE *base = g_amirfb_active_fb;
    ULONG frame_bytes = (ULONG)w * h * bpp;

    if (!base || base < g_framebuffer ||
        base + frame_bytes > g_framebuffer + g_framebuffer_size)
        return g_framebuffer;
    return base;
}

/* ---- dirty-region queue integration (P2, issue #6, completing #5) -------
 *
 * One global queue: this driver serves one client at a time (issue
 * scoped separately), so there's exactly one "what changed since the
 * last successful drain" state to track, not one per connection.
 *
 * Signal protocol: the server task allocates one Exec signal bit at
 * startup and remembers its own Task pointer; AmirfbServerPushDirty()
 * (called from card render hooks, a different task's context, possibly
 * at interrupt time) does the push then Signal()s that bit. The
 * connection loop waits on this bit combined with the client socket's
 * readiness via WaitSelect() (the standard bsdsocket idiom for mixing
 * socket I/O with arbitrary Exec signals in one blocking wait -- confirmed
 * against real NDK headers, not assumed), so it reacts promptly to new
 * dirty data without polling and without abandoning blocking-style I/O
 * for the normal client-request path. */
static dirty_queue g_dirty_queue;
static struct Task *g_server_task;
static LONG g_dirty_signal_num = -1;   /* AllocSignal() result; -1 = none allocated */

/* issue #33: bumped once per real FramebufferUpdate this task actually
 * ships to the connected client (amirfb_try_send_update, below) -- a
 * cursor-only send doesn't count, only actual framebuffer content
 * (a full frame or a drained batch of dirty rects). AmirfbWaitVerticalSync
 * (amirfb_card.c) polls this to pace double-buffering applications to our
 * real "can we actually get a frame out over the wire" cadence, per the
 * BoardInfo spec's own "best-effort, no real vblank" wording for a board
 * with no CRTC, instead of a fictional fixed refresh rate.
 *
 * No Disable()/Enable() here, unlike every other cross-task global in
 * this file: this one flows the OPPOSITE direction (this task is the
 * sole writer, an arbitrary caller task on the other side is the sole
 * reader), so there's no concurrent-writer race to guard against -- only
 * a reader needing an atomic snapshot, which a naturally-aligned ULONG
 * load/store already gives for free on 68020 without any lock.
 *
 * issue #78: with the write-coalescing send buffer, "shipped" means
 * FLUSHED to the socket, not merely appended -- so the send paths set
 * g_amirfb_vsync_bump_pending instead of bumping directly, and the
 * loop's structural flush point (serve_connection, right before
 * WaitSelect) bumps the generation once per successful flush that had a
 * content batch behind it. Same once-per-real-update-cycle rate as
 * before (batches flush every loop iteration); the counter just never
 * gets ahead of bytes actually handed to the TCP stack. */
ULONG g_amirfb_vsync_generation;
static int g_amirfb_vsync_bump_pending;

void AmirfbServerPushDirty(const dirty_rec *rec)
{
    /* issue #53: the periodic tile-hash scan (amirfb_tile_changed, below)
     * also calls dirty_queue_push() directly, from the consumer's own
     * task -- making it a second producer alongside card hooks, which can
     * run "sometimes at interrupt time" per CLAUDE.md. Without this,
     * a hook could preempt the tile-hash scan's own push mid-write to
     * recs[]/tail, and both writers advancing tail leaves one ring slot
     * never actually written. Disable()/Enable() (not Forbid()/Permit(),
     * which don't block interrupts) makes both push sites mutually
     * exclusive against each other and against interrupt-time hooks. */
    Disable();
    dirty_queue_push(&g_dirty_queue, rec);
    Enable();
    if (g_server_task && g_dirty_signal_num >= 0)
        Signal(g_server_task, 1UL << g_dirty_signal_num);
}

/* ---- tile-hash scanning (P3, issue #10) ----------------------------------
 *
 * Catches direct CPU writes under LockBitMap, which no render-vector hook
 * can see at all -- confirmed live: opening a Workbench menu renders its
 * dropdown correctly into the shadow buffer but produces zero records
 * through any hook, including a temporarily-instrumented
 * BlitRectNoMaskComplete (the one deliberately-unhooked vector), proving
 * this is genuinely unobservable rather than a missing hook. See
 * src/rfb/tile_hash.h.
 *
 * Runs from the server's own task (not a card hook), paced by
 * serve_connection's WaitSelect() timeout rather than a separate
 * timer.device -- see AMIRFB_TILE_HASH_INTERVAL below. Pushes discovered
 * changes directly into g_dirty_queue (no Signal() needed: we're already
 * about to check amirfb_try_send_update() in the same loop iteration).
 *
 * Sized for the largest registered mode (issue #29, AMIRFB_MAX_WIDTH/
 * HEIGHT in amirfb_card.h), not whichever is currently active -- a
 * static array needs a compile-time bound. tile_hash_scan is always
 * called with the real active width/height, so a smaller active mode
 * just uses a sub-region of this array; re-priming happens per
 * connection regardless (see serve_connection). */
#define AMIRFB_TILE_HASH_MAX_TILES \
    (((AMIRFB_MAX_WIDTH + TILE_HASH_TILE_SIZE - 1) / TILE_HASH_TILE_SIZE) * \
     ((AMIRFB_MAX_HEIGHT + TILE_HASH_TILE_SIZE - 1) / TILE_HASH_TILE_SIZE))
static uint32_t g_tile_hashes[AMIRFB_TILE_HASH_MAX_TILES];

/* WaitSelect's own idle-wakeup timeout (serve_connection, below) -- bounds
 * how promptly an otherwise-quiet connection notices new dirty data.
 * Historical note (issue #54, superseded by issue #66): this used to also
 * pace a periodic FULL tile-hash sweep ("only re-scan every
 * AMIRFB_TILE_HASH_INTERVAL_US"), gated on real elapsed time rather than
 * "did this iteration have nothing else to do" specifically because the
 * latter starved the scan under any client keeping a live incremental
 * session (socket has data almost every iteration, so the idle-timeout
 * path rarely fires). That whole elapsed-time gate is gone now -- see the
 * issue #66 comment at this function's call site in serve_connection's
 * loop -- because it assumed a full sweep was cheap enough to run inline
 * once per interval, which turned out to be false by two orders of
 * magnitude (9+ real seconds, live-measured under Copperline). The scan
 * itself is now chunked (AMIRFB_TILE_HASH_CHUNK_TILES below) and runs
 * unconditionally every iteration instead of being time-gated at all. */
#define AMIRFB_TILE_HASH_INTERVAL_US 500000

/* issue #66: tiles visited per tile_hash_scan_chunk() call in
 * serve_connection's loop -- bounds how long any single loop iteration
 * can be blocked hashing, so the connection stays responsive to client
 * bytes and the dirty signal throughout a sweep instead of stalling for
 * its entire duration.
 *
 * Raised 4 -> 32 with issue #72's hash rework: the original constant was
 * sized against byte-at-a-time FNV-1a's live-measured ~19.5ms/tile
 * (4 tiles ~= 78ms/iteration under Copperline); the reworked hash
 * (longword rotate-xor, one multiply per row -- see tile_hash.c) cuts
 * per-tile cost by well over an order of magnitude, so 32 tiles fits
 * comfortably inside the same per-iteration latency budget while a full
 * 800x600 sweep (475 tiles) completes in ~15 chunks instead of ~119 --
 * worst-case detection latency for LockBitMap CPU writes drops from
 * minute-class to seconds even on a fully idle connection (one chunk per
 * 500ms idle wakeup). Still not profile-tunable (see
 * TILE_HASH_TILE_SIZE's own note and docs/proposal.md's separate
 * emulated/real-hardware tuning profiles, issue #16); a fixed modest
 * chunk stays safe regardless of host speed. */
#define AMIRFB_TILE_HASH_CHUNK_TILES 32

/* issue #75: accumulator merging horizontally-adjacent changed tiles
 * into one span before pushing. The chunked scan visits tiles in
 * row-major order, so a scroll/repaint dirtying a run of tiles in one
 * tile row used to cost one dirty_rec -- and downstream one complete
 * FramebufferUpdate message, i.e. two send() calls -- PER TILE; merging
 * turns a contiguous run into a single rec/message. Purely consumer-task
 * state (lives on serve_connection's loop, passed as the scan callback's
 * ctx and flushed right after each chunk call), so the interrupt-time
 * hook producers and the issue-#53 Disable()/Enable() discipline are
 * untouched. Spans never merge across chunk calls (each call flushes) or
 * across the scan's wrap-around (the wrap changes y, failing the
 * same-row check) -- both just cost an extra rec, never a wrong one. */
struct amirfb_tile_span {
    int have;
    uint16_t x, y, w, h;
};

static void amirfb_tile_span_flush(struct amirfb_tile_span *span)
{
    dirty_rec rec;

    if (!span->have)
        return;
    span->have = 0;
    memset(&rec, 0, sizeof(rec));
    rec.op = DIRTY_OP_GENERIC;
    rec.x = span->x; rec.y = span->y; rec.w = span->w; rec.h = span->h;
    /* See the matching Disable()/Enable() comment in AmirfbServerPushDirty
     * (issue #53) -- this is the tile-hash scan's own push, the second
     * producer that needs to be mutually exclusive with card hooks. */
    Disable();
    dirty_queue_push(&g_dirty_queue, &rec);
    Enable();
}

static void amirfb_tile_changed(void *ctx, uint16_t x, uint16_t y, uint16_t w, uint16_t h)
{
    struct amirfb_tile_span *span = ctx;

    if (span->have && y == span->y && h == span->h &&
        x == (uint16_t)(span->x + span->w)) {
        span->w = (uint16_t)(span->w + w);
        return;
    }
    amirfb_tile_span_flush(span);
    span->x = x; span->y = y; span->w = w; span->h = h;
    span->have = 1;
}

struct conn {
    int fd;
    rfb_pixfmt pixfmt;   /* client's negotiated format, via on_set_pixel_format */
    int pending_request;      /* an unanswered FramebufferUpdateRequest exists */
    int pending_incremental;  /* ...and it was incremental (defer if nothing dirty) */
    int first_update_pending; /* next answer must be a full baseline frame */
    ULONG cursor_generation_sent; /* g_amirfb_cursor_generation last sent to
                                    * this client (0 == never sent) */
    int cursor_supported;     /* client's SetEncodings included -239 */
    int hextile_supported;    /* client's SetEncodings included Hextile (5) */
    int rre_supported;        /* client's SetEncodings included RRE (2) */
    int copyrect_supported;   /* client's SetEncodings included CopyRect (1) */
    uint16_t width, height;   /* geometry this connection last announced to
                               * the client (issue #13) -- compared each
                               * loop iteration against the live
                               * g_amirfb_active_geometry global to detect
                               * a mid-connection mode switch. */
    uint8_t native_bpp;       /* the announced mode's framebuffer
                               * bytes/pixel (1 = 8-bit CLUT, 2 = R5G6B5),
                               * captured from the same packed geometry
                               * read as width/height (issue #11: the same
                               * resolution exists at both depths, so this
                               * is not derivable from dimensions). */
    int showing_splash;       /* issue #62: last frame sent this client was
                               * the idle splash, not real content -- so
                               * when the board goes active we know to
                               * resend a real full-frame baseline. */
    const uint8_t *fb_base;   /* issue #63: the displayed screen's
                               * framebuffer base this connection is
                               * serving from -- snapshotted (via
                               * amirfb_snapshot_base) together with
                               * width/height/native_bpp, by the same
                               * discipline: every send/scan path reads
                               * THIS, never g_amirfb_active_fb directly,
                               * so a rect is always encoded against the
                               * base its geometry was computed with.
                               * Compared each loop iteration in
                               * amirfb_handle_mode_switch to catch a
                               * screen switch between two same-geometry
                               * screens (base-only change). */
    size_t tile_scan_cursor;  /* issue #66: g_tile_hashes is scanned a few
                               * tiles at a time via tile_hash_scan_chunk()
                               * every loop iteration rather than all at
                               * once (a full sweep is CPU-bound, not
                               * quick -- 9+ seconds live-measured under
                               * Copperline for 800x600) -- this is where
                               * that scan is up to. Reset to 0 wherever
                               * geometry changes underneath it (a stale
                               * cursor indexes the previous width's tile
                               * grid), matching every OTHER full/one-off
                               * tile_hash_scan() call site in this file. */
};

static int sock_write_raw(struct conn *c, const uint8_t *buf, size_t len)
{
    while (len > 0) {
        long n = send(c->fd, (char *)buf, (long)len, 0);
        if (n <= 0)
            return -1;
        buf += n;
        len -= (size_t)n;
    }
    return 0;
}

/* issue #78: write-coalescing layer in front of the socket. Even after
 * #75's structural batching, every MESSAGE still cost its own send()
 * call or two -- worst case, amirfb_try_send_update's drain loop sending
 * up to DIRTY_QUEUE_CAPACITY tiny synthesised FillRect/CopyRect messages
 * (~20 bytes each) as up to ~2N separate send()s for well under a
 * kilobyte of payload, on a stack where per-call overhead is comparable
 * to the bytes moved (see AMIRFB_ROW_BATCH_BYTES's own comment). So:
 * sock_write (the single choke point every write in this file and every
 * rfb_session ops.write goes through) now appends to a static buffer,
 * flushing when full; payloads at/above AMIRFB_SEND_BUF_BYPASS skip the
 * copy and go straight out after flushing whatever's pending (order
 * preserved), so bulk data (full-width Raw runs, big Hextile strips) is
 * never double-copied.
 *
 * The one structural flush point is serve_connection's loop, right
 * before WaitSelect -- every send path in this file returns to that
 * loop, so nothing can sit buffered while the task blocks. Two more
 * flushes cover the paths that DON'T reach it: right after
 * rfb_session_start (its greeting must reach the client before we wait
 * for the client's reply -- request/response deadlock otherwise) and on
 * serve_connection's exit path (so a final SecurityResult/error isn't
 * dropped with the connection). Failure semantics unchanged: a failed
 * flush fails the sock_write/flush call that triggered it, and the loop
 * tears the connection down exactly as it did for a failed direct
 * send() -- never resuming a half-sent stream.
 *
 * Static single-buffer state, like every other send buffer here (one
 * client at a time); reset per connection in serve_connection so a dead
 * connection's unflushed tail can't leak into the next session. */
#define AMIRFB_SEND_BUF_LEN    8192
#define AMIRFB_SEND_BUF_BYPASS 2048

static uint8_t g_send_buf[AMIRFB_SEND_BUF_LEN];
static size_t g_send_buf_used;

static int amirfb_send_flush(struct conn *c)
{
    size_t n = g_send_buf_used;

    g_send_buf_used = 0;
    if (n == 0)
        return 0;
    return sock_write_raw(c, g_send_buf, n);
}

static int sock_write(void *ctx, const uint8_t *buf, size_t len)
{
    struct conn *c = ctx;

    if (len >= AMIRFB_SEND_BUF_BYPASS) {
        if (amirfb_send_flush(c) < 0)
            return -1;
        return sock_write_raw(c, buf, len);
    }
    if (g_send_buf_used + len > AMIRFB_SEND_BUF_LEN) {
        if (amirfb_send_flush(c) < 0)
            return -1;
    }
    memcpy(g_send_buf + g_send_buf_used, buf, len);
    g_send_buf_used += len;
    return 0;
}

static void on_set_pixel_format(void *ctx, const rfb_pixfmt *pf)
{
    struct conn *c = ctx;
    c->pixfmt = *pf;
}

static void on_encodings(void *ctx, const int32_t *encodings, size_t count)
{
    struct conn *c = ctx;
    size_t i;

    c->cursor_supported    = 0;
    c->hextile_supported   = 0;
    c->rre_supported       = 0;
    c->copyrect_supported  = 0;
    for (i = 0; i < count; i++) {
        if (encodings[i] == RFB_ENC_PSEUDO_CURSOR)
            c->cursor_supported = 1;
        else if (encodings[i] == RFB_ENC_HEXTILE)
            c->hextile_supported = 1;
        else if (encodings[i] == RFB_ENC_RRE)
            c->rre_supported = 1;
        else if (encodings[i] == RFB_ENC_COPYRECT)
            c->copyrect_supported = 1;
    }
}

/* issue #30: the real Amiga pointer's shape, polled from BoardInfo's
 * Mouse* fields by amirfb_poll_cursor() (amirfb_card.c) and pushed here
 * via AmirfbServerUpdateCursor() -- replaces the old #15 fixed-16x16-
 * placeholder entirely (see rfb_server.h's own comment on why: the real
 * cursor already composites into board memory via the core's own
 * EnableSoftSprite/Default, so a synthetic overlay on top of that would
 * just be a second, wrong-shaped cursor, not a fallback).
 *
 * g_amirfb_cursor_generation starts at 0 ("nothing captured yet", the
 * only state where a connection sends no cursor at all rather than a
 * placeholder) and increments on every genuinely different capture
 * (issue #53-style Disable()/Enable() critical section around the
 * whole read-modify-write, same rationale as AmirfbServerPushDirty:
 * the producer -- a card hook -- runs "sometimes at interrupt time"). */
static UWORD g_amirfb_cursor_width, g_amirfb_cursor_height;
static WORD  g_amirfb_cursor_hotspot_x, g_amirfb_cursor_hotspot_y;
static UBYTE g_amirfb_cursor_mask[AMIRFB_CURSOR_MASK_BYTES];
static UWORD g_amirfb_cursor_pixels[AMIRFB_CURSOR_MAX_PIXELS];
static ULONG g_amirfb_cursor_generation;

void AmirfbServerUpdateCursor(UWORD width, UWORD height, WORD hotspot_x, WORD hotspot_y,
                              const UBYTE *mask, const UWORD *pixels)
{
    size_t mask_bytes, pixel_count;

    if (width == 0 || height == 0 ||
        width > AMIRFB_CURSOR_MAX_WIDTH || height > AMIRFB_CURSOR_MAX_HEIGHT)
        return;

    mask_bytes  = (size_t)((width + 7) / 8) * height;
    pixel_count = (size_t)width * height;

    Disable();
    g_amirfb_cursor_width      = width;
    g_amirfb_cursor_height     = height;
    g_amirfb_cursor_hotspot_x  = hotspot_x;
    g_amirfb_cursor_hotspot_y  = hotspot_y;
    CopyMem((CONST_APTR)mask, g_amirfb_cursor_mask, (ULONG)mask_bytes);
    CopyMem((CONST_APTR)pixels, g_amirfb_cursor_pixels, (ULONG)(pixel_count * sizeof(UWORD)));
    g_amirfb_cursor_generation++;
    Enable();
}

/* issue #11: the current CLUT palette, one R,G,B UBYTE triple per index
 * (0-255 each -- see rfb_server.h's own comment). g_amirfb_clut_generation
 * mirrors the cursor/vsync generation-counter pattern already established
 * here: bumped on every update so the send path (below) can tell "have I
 * already encoded against the current palette" without re-copying/
 * re-converting 256 entries speculatively on every single rect. */
static UBYTE g_amirfb_clut[AMIRFB_CLUT_ENTRIES][3];
static ULONG g_amirfb_clut_generation;

void AmirfbServerUpdateClut(UWORD start, UWORD count, const UBYTE *rgb)
{
    UWORD i;

    if (start >= AMIRFB_CLUT_ENTRIES)
        return;
    if ((ULONG)start + count > AMIRFB_CLUT_ENTRIES)
        count = (UWORD)(AMIRFB_CLUT_ENTRIES - start);

    Disable();
    for (i = 0; i < count; i++) {
        g_amirfb_clut[start + i][0] = rgb[i * 3 + 0];
        g_amirfb_clut[start + i][1] = rgb[i * 3 + 1];
        g_amirfb_clut[start + i][2] = rgb[i * 3 + 2];
    }
    g_amirfb_clut_generation++;
    Enable();
}

/* Sends the current cursor shape as its own complete, one-rect
 * FramebufferUpdate message (same self-contained-message rationale as
 * amirfb_send_dirty_rec, issue #36) -- unsolicited, not gated on a
 * pending FramebufferUpdateRequest, matching the already-reviewed
 * precedent for unsolicited resize announcements (issue #50). Snapshots
 * the shared state under Disable()/Enable() into locals first (matching
 * the producer's own critical section width) so the actual encode/
 * socket-write work -- unbounded in time -- never happens with
 * interrupts disabled. Per-pixel native-R5G6B5 -> connection pixfmt
 * conversion happens here (rfb_pixfmt_convert_pixel), not in the shared
 * state itself, since that state has no connection to be format-specific
 * for. */
static void amirfb_send_cursor_rect(struct conn *c)
{
    /* static, not stack locals: this process's stack is NP_StackSize=8192
     * (InitCard's CreateNewProcTags) and these four buffers alone total
     * ~15.7KB (mask 192 + native_pixels 3072 + dst_pixels 6144 + buf
     * ~6348) -- would overrun it outright as locals. Same rationale as
     * every other buffer this size in this file (AMIRFB_HEXTILE_BUF_LEN's
     * `buf`, the row-batch `batch_buf`s) and as amirfb_poll_cursor's own
     * mask/pixels in amirfb_card.c (issue #30, confirmed live: the
     * matching stack-local mistake there hung the whole server process). */
    static UWORD width, height;
    static WORD hotspot_x, hotspot_y;
    static UBYTE mask[AMIRFB_CURSOR_MASK_BYTES];
    static UWORD native_pixels[AMIRFB_CURSOR_MAX_PIXELS];
    static uint32_t dst_pixels[AMIRFB_CURSOR_MAX_PIXELS];
    static ULONG generation;
    static uint8_t buf[RFB_RECT_HEADER_LEN + AMIRFB_CURSOR_MAX_PIXELS * 4 + AMIRFB_CURSOR_MASK_BYTES];
    uint8_t hdr[4];
    size_t pixel_count, i;
    size_t n;

    Disable();
    width      = g_amirfb_cursor_width;
    height     = g_amirfb_cursor_height;
    hotspot_x  = g_amirfb_cursor_hotspot_x;
    hotspot_y  = g_amirfb_cursor_hotspot_y;
    generation = g_amirfb_cursor_generation;
    CopyMem(g_amirfb_cursor_mask, mask, (ULONG)sizeof(mask));
    CopyMem(g_amirfb_cursor_pixels, native_pixels, (ULONG)sizeof(native_pixels));
    Enable();

    if (width == 0 || height == 0)
        return;

    pixel_count = (size_t)width * height;
    for (i = 0; i < pixel_count; i++)
        dst_pixels[i] = rfb_pixfmt_convert_pixel(native_pixels[i], &c->pixfmt);

    n = rfb_encode_cursor(buf, (uint16_t)hotspot_x, (uint16_t)hotspot_y,
                          width, height, mask, dst_pixels, &c->pixfmt);
    if (sock_write(c, hdr, rfb_write_update_header(hdr, 1)) < 0)
        return;
    sock_write(c, buf, n);
    c->cursor_generation_sent = generation;
}

/* Raw-encode (converting per the client's negotiated pixfmt if needed) an
 * arbitrary sub-rectangle of the shadow framebuffer -- one row at a time
 * via a small static staging buffer, not a whole-frame buffer, which at
 * worst case (32bpp) would be 800*600*4 = 1.92MB, eating most of the
 * proposal's stated 4MB-fast-minimum floor for nothing. The Raw path for
 * amirfb_send_content (below) -- used when the client didn't advertise
 * Hextile (issue #36), for the full-frame baseline and DIRTY_OP_GENERIC/
 * PALETTE records alike, all of which have no synthesis available and
 * must be re-encoded from the shadow.
 *
 * Real clients commonly negotiate their own preferred format instead of
 * accepting ServerInit's declared one (e.g. TigerVNC defaults to 32bpp
 * RGB888) -- RFC 6143 makes SetPixelFormat client-authoritative for all
 * subsequent updates, so sending native bytes regardless would silently
 * corrupt the image on any such client (found live: a real TigerVNC
 * connection showed a tiled, wrong-colour mess before this path existed). */
/* Batch several scanlines per send() rather than one syscall per row: on
 * real/emulated bsdsocket.library, per-call overhead (locking, protocol
 * stack traversal) dwarfs a modern host's, so a 600-row full-frame update
 * was paying for 600 send()s where one (or a handful) would do. Sized well
 * under the proposal's 4MB-fast-minimum floor. */
#define AMIRFB_ROW_BATCH_BYTES 16384

/* issue #71: cached palette-index -> packed-client-pixel LUT for the
 * CLUT send path below. rfb_pixfmt_convert_clut_pixel costs three 32-bit
 * divisions per call -- per PIXEL, that's the exact pathology issue #66
 * already fixed for the R5G6B5 path (~71us/pixel live-measured, almost
 * all division) -- but per palette ENTRY, once per palette or format
 * change, it's 256 calls total and irrelevant. So: rebuild only when
 * g_amirfb_clut_generation (bumped by AmirfbServerUpdateClut under
 * Disable) or the client's negotiated pixfmt changes, and let the
 * per-pixel work in the send loop collapse to one table load.
 *
 * The generation is re-read inside the same Disable()/Enable() critical
 * section that snapshots the palette, so the cached generation can never
 * claim a NEWER palette than the bytes the LUT was actually built from;
 * a bump landing just after only means one extra rebuild on the next
 * rect (and the palette hook pushes a full-screen DIRTY_OP_PALETTE
 * record anyway, so a resend at the new palette always follows).
 *
 * g_clut_lut_pixfmt is compared/stored with memcmp/memcpy over the whole
 * struct: every pixfmt reaching here was built by memset-first
 * constructors (rfb_pixfmt_r5g6b5/rfb_pixfmt_read), so padding bytes are
 * always zero and whole-struct compare is exact. Its zeroed initial
 * state (bits_per_pixel 0) can't match any client-negotiable format, so
 * the first call always builds -- no separate "built" flag needed. */
static uint32_t g_clut_lut[AMIRFB_CLUT_ENTRIES];
static ULONG g_clut_lut_generation;
static rfb_pixfmt g_clut_lut_pixfmt;

static void amirfb_refresh_clut_lut(const rfb_pixfmt *pf)
{
    static uint8_t clut_snapshot[AMIRFB_CLUT_ENTRIES][3];
    ULONG gen;

    if (g_clut_lut_generation == g_amirfb_clut_generation &&
        memcmp(pf, &g_clut_lut_pixfmt, sizeof(*pf)) == 0)
        return;

    Disable();
    gen = g_amirfb_clut_generation;
    CopyMem(g_amirfb_clut, clut_snapshot, (ULONG)sizeof(clut_snapshot));
    Enable();

    rfb_pixfmt_build_clut_lut(clut_snapshot, pf, g_clut_lut);
    g_clut_lut_generation = gen;
    memcpy(&g_clut_lut_pixfmt, pf, sizeof(*pf));
}

/* issue #11: CLUT-source path for amirfb_send_shadow_rect -- always a
 * palette-lookup conversion into the client's true-colour format (never
 * raw passthrough, unlike the R5G6B5 case below: an index byte on the
 * wire means nothing to a client without our exact current palette).
 * Per-pixel work is one load from the cached LUT above (issue #71);
 * whole-rect palette consistency still holds, now because the LUT is
 * only ever rebuilt between rects, not because of a per-rect snapshot. */
static void amirfb_send_shadow_rect_clut(struct conn *c, uint16_t x, uint16_t y,
                                         uint16_t w, uint16_t h)
{
    uint8_t hdr[RFB_RECT_HEADER_LEN];
    static uint8_t batch_buf[AMIRFB_ROW_BATCH_BYTES];
    size_t stride = (size_t)c->width;
    const uint8_t *src = c->fb_base + (size_t)y * stride + (size_t)x;
    size_t bytespp = rfb_pixfmt_bytespp(&c->pixfmt);
    size_t row_bytes = (size_t)w * bytespp;
    uint16_t rows_per_batch = (uint16_t)(AMIRFB_ROW_BATCH_BYTES / row_bytes);
    uint16_t row = 0;

    if (rows_per_batch < 1)
        rows_per_batch = 1;

    amirfb_refresh_clut_lut(&c->pixfmt);

    if (sock_write(c, hdr, rfb_write_rect_header(hdr, x, y, w, h, RFB_ENC_RAW)) < 0)
        return;

    while (row < h) {
        uint16_t n = (uint16_t)(h - row);
        uint16_t i;
        if (n > rows_per_batch)
            n = rows_per_batch;
        for (i = 0; i < n; i++)
            rfb_pixfmt_convert_clut_row(src + (size_t)i * stride, w, &c->pixfmt,
                                        g_clut_lut,
                                        batch_buf + (size_t)i * row_bytes);
        if (sock_write(c, batch_buf, (size_t)n * row_bytes) < 0)
            return;
        src += (size_t)n * stride;
        row = (uint16_t)(row + n);
    }
}

static void amirfb_send_shadow_rect(struct conn *c, uint16_t x, uint16_t y,
                                    uint16_t w, uint16_t h)
{
    uint8_t hdr[RFB_RECT_HEADER_LEN];
    /* The real byte layout P96 is rendering the *active* mode into, not
     * the static array's max-mode bound -- AmirfbCalculateBytesPerRow
     * computes the same width*bytesperpixel for whatever mode is active,
     * so this must match it exactly. Uses c->width and c->fb_base -- NOT
     * fresh g_amirfb_active_geometry/g_amirfb_active_fb reads -- for the
     * same reason as the periodic tile_hash_scan call in serve_connection:
     * an independent re-read here could observe a newer width (or, issue
     * #63, a newer screen's base) than whatever geometry the rect being
     * sent (x/y/w/h, the caller's parameters) was actually computed
     * against, misaligning every row read. c->width/c->fb_base are always
     * consistent with whatever's currently being sent, by construction.
     *
     * issue #11: CLUT-format screens branch out to
     * amirfb_send_shadow_rect_clut above instead -- a 1-byte/pixel index
     * source has nothing in common with this function's R5G6B5-source
     * logic below (no raw passthrough is ever possible for it). */
    size_t stride = (size_t)c->width * AMIRFB_BYTESPERPIXEL;
    const uint8_t *src = c->fb_base + (size_t)y * stride + (size_t)x * AMIRFB_BYTESPERPIXEL;
    uint16_t row = 0;

    if (c->native_bpp == 1) {
        amirfb_send_shadow_rect_clut(c, x, y, w, h);
        return;
    }

    if (sock_write(c, hdr, rfb_write_rect_header(hdr, x, y, w, h, RFB_ENC_RAW)) < 0)
        return;

    if (rfb_pixfmt_is_r5g6b5(&c->pixfmt)) {
        size_t row_bytes = (size_t)w * AMIRFB_BYTESPERPIXEL;

        if (row_bytes == stride) {
            /* Rect spans the full scanline width: source rows are already
             * contiguous in the shadow buffer -- one write for the whole
             * rect (a full-frame baseline becomes a single send()). */
            if (sock_write(c, src, (size_t)h * row_bytes) < 0)
                return;
        } else {
            static uint8_t batch_buf[AMIRFB_ROW_BATCH_BYTES];
            uint16_t rows_per_batch = (uint16_t)(AMIRFB_ROW_BATCH_BYTES / row_bytes);
            if (rows_per_batch < 1)
                rows_per_batch = 1;

            while (row < h) {
                uint16_t n = (uint16_t)(h - row);
                uint16_t i;
                if (n > rows_per_batch)
                    n = rows_per_batch;
                for (i = 0; i < n; i++)
                    memcpy(batch_buf + (size_t)i * row_bytes,
                           src + (size_t)i * stride, row_bytes);
                if (sock_write(c, batch_buf, (size_t)n * row_bytes) < 0)
                    return;
                src += (size_t)n * stride;
                row = (uint16_t)(row + n);
            }
        }
    } else {
        static uint8_t batch_buf[AMIRFB_ROW_BATCH_BYTES];
        size_t bytespp = rfb_pixfmt_bytespp(&c->pixfmt);
        size_t row_bytes = (size_t)w * bytespp;
        uint16_t rows_per_batch = (uint16_t)(AMIRFB_ROW_BATCH_BYTES / row_bytes);
        if (rows_per_batch < 1)
            rows_per_batch = 1;

        while (row < h) {
            uint16_t n = (uint16_t)(h - row);
            uint16_t i;
            if (n > rows_per_batch)
                n = rows_per_batch;
            for (i = 0; i < n; i++)
                rfb_pixfmt_convert_row(src + (size_t)i * stride, w, &c->pixfmt,
                                       batch_buf + (size_t)i * row_bytes);
            if (sock_write(c, batch_buf, (size_t)n * row_bytes) < 0)
                return;
            src += (size_t)n * stride;
            row = (uint16_t)(row + n);
        }
    }
}

/* Hextile alternative to amirfb_send_shadow_rect (issue #36): the workhorse
 * re-encode path for DIRTY_OP_GENERIC/PALETTE records and full-frame
 * baselines, which have no cheaper synthesis available. rfb_encode_hextile()
 * sizes its output for the worst case (every tile needing all 255
 * distinct-colour subrects) -- for a rect as large as the full screen that
 * would be several megabytes, non-viable against the proposal's stated
 * 4MB-fast-minimum floor. So instead of one call across the whole (x,y,w,h),
 * this slices it into single-tile-row-tall strips (RFB_HEXTILE_TILE_SIZE
 * pixels), each encoded into a small fixed buffer -- bounding the buffer
 * to a fixed size regardless of how large the request is. Since issue
 * #75 the strips all ship as rects of one FramebufferUpdate message
 * (their count is knowable up front, see the function body) rather than
 * each as its own complete one-rect message; either shape is fine by
 * RFC 6143, this one just halves the send() calls.
 *
 * AMIRFB_HEXTILE_BUF_LEN is meant to be exactly the worst case for one such
 * strip at the widest registered mode and the largest pixel format we
 * support (32bpp). It previously UNDERCOUNTED by one byte per tile: a
 * non-solid tile's real worst case (SUBRECTS_COLOURED, see
 * hex_encode_tile() in rfb_encode.c) is subenc(1) + bg-pixel(bytespp) +
 * num-subrects(1) + 255 * (colour(bytespp) + xy(1) + wh(1)) -- TWO leading
 * 1-byte fields (subenc, then separately the subrect count written right
 * before hex_emit_runs), not one. The old formula's leading "1" only
 * accounted for subenc and silently dropped the count byte. For
 * AMIRFB_HEXTILE_TILES_PER_ROW=64 (1024/16) that under-sized the static
 * `buf` below by up to 64 bytes whenever a row of tiles collectively hit
 * their true worst case (dense, highly multi-coloured content -- most
 * likely exactly during a full-frame resend right after a mode switch,
 * when Workbench redraws everything fresh) -- a real static-buffer
 * overflow corrupting whatever global happens to sit after `buf` in the
 * BSS segment, which could then surface as a completely unrelated-looking
 * fault later (plausibly explaining the still-intermittent Hextile-out-
 * of-bounds disconnect, issue #28, surviving three separate geometry-race
 * fixes in this same investigation -- this bug doesn't need any race at
 * all to trigger, just sufficiently colourful pixel data). */
#define AMIRFB_HEXTILE_MAX_BYTESPP 4
#define AMIRFB_HEXTILE_TILE_WORST_CASE \
    (2 + AMIRFB_HEXTILE_MAX_BYTESPP + 255 * (AMIRFB_HEXTILE_MAX_BYTESPP + 2))
#define AMIRFB_HEXTILE_TILES_PER_ROW \
    ((AMIRFB_MAX_WIDTH + RFB_HEXTILE_TILE_SIZE - 1) / RFB_HEXTILE_TILE_SIZE)
#define AMIRFB_HEXTILE_BUF_LEN \
    (RFB_RECT_HEADER_LEN + AMIRFB_HEXTILE_TILES_PER_ROW * AMIRFB_HEXTILE_TILE_WORST_CASE)

static void amirfb_send_shadow_rect_hextile(struct conn *c, uint16_t x, uint16_t y,
                                            uint16_t w, uint16_t h)
{
    /* 4 leading bytes reserved for the FramebufferUpdate header (issue
     * #75) so the first strip goes out in the same send() as it. */
    static uint8_t buf[4 + AMIRFB_HEXTILE_BUF_LEN];
    /* Uses c->width/c->fb_base, not fresh g_amirfb_active_geometry/
     * g_amirfb_active_fb reads -- see amirfb_send_shadow_rect's identical
     * comment. */
    size_t stride = (size_t)c->width * c->native_bpp;
    /* issue #75: the strip count is known up front, so all strips ship
     * as rects of ONE FramebufferUpdate message (header written once,
     * nrects = strips) instead of each strip being its own complete
     * one-rect message -- halving the send() count on a path where
     * bsdsocket per-call overhead is comparable to the bytes moved (see
     * AMIRFB_ROW_BATCH_BYTES's own comment). Still one bounded-buffer
     * encode+send per strip; a mid-message sock_write failure just
     * abandons the message, fine because a failed send means the
     * connection is dead (serve_connection tears it down, never resumes
     * the stream). */
    uint16_t nstrips = (uint16_t)((h + RFB_HEXTILE_TILE_SIZE - 1) / RFB_HEXTILE_TILE_SIZE);
    uint16_t row = 0;
    int first = 1;

    /* Once per call, not per strip, so every strip of this message shows
     * the same palette. */
    if (c->native_bpp == 1)
        amirfb_refresh_clut_lut(&c->pixfmt);

    while (row < h) {
        uint16_t this_h = (uint16_t)(h - row);
        size_t n;

        if (this_h > RFB_HEXTILE_TILE_SIZE)
            this_h = RFB_HEXTILE_TILE_SIZE;

        if (c->native_bpp == 1)
            n = rfb_encode_hextile_clut(buf + 4, c->fb_base, stride, x,
                                        (uint16_t)(y + row), w, this_h,
                                        &c->pixfmt, g_clut_lut);
        else
            n = rfb_encode_hextile(buf + 4, c->fb_base, stride, x,
                                   (uint16_t)(y + row), w, this_h, &c->pixfmt);
        if (first) {
            rfb_write_update_header(buf, nstrips);
            if (sock_write(c, buf, 4 + n) < 0)
                return;
            first = 0;
        } else {
            if (sock_write(c, buf + 4, n) < 0)
                return;
        }
        row = (uint16_t)(row + this_h);
    }
}

/* Dispatches a shadow-buffer re-encode to Hextile (if the client
 * advertised it) or Raw (unchanged path, still a single message --
 * amirfb_send_shadow_rect's own batching keeps its buffer small already,
 * see its doc comment). Always sends at least one complete message, never
 * appends to one the caller started -- see amirfb_send_cursor_rect and
 * amirfb_send_dirty_rec for why every physical rect is self-contained. */
static void amirfb_send_content(struct conn *c, uint16_t x, uint16_t y,
                                uint16_t w, uint16_t h)
{
    if (c->hextile_supported) {
        amirfb_send_shadow_rect_hextile(c, x, y, w, h);
        return;
    }

    {
        uint8_t hdr[4];
        if (sock_write(c, hdr, rfb_write_update_header(hdr, 1)) < 0)
            return;
        amirfb_send_shadow_rect(c, x, y, w, h);
    }
}

/* Uses c->width/c->height -- the geometry already announced to THIS
 * client (set once at connect, updated exactly once per resize in
 * amirfb_handle_mode_switch) -- never the raw g_amirfb_active_geometry
 * global directly. That global can be updated again by the producer at
 * any time (no lock, single-writer ring buffer); re-reading it here would
 * risk sending a rect sized differently from what a just-sent resize
 * announcement told the client to expect, which a correct client reports
 * as a decode error (seen live as TigerVNC's "Hextile out of bounds"). */
/* Sends the cursor only when it's genuinely changed since this connection
 * last got a copy (generation compare, not a one-shot flag -- issue #30
 * replaces the old #15 single-send-per-connection placeholder with a
 * live-updating shape, since the real Amiga pointer changes over the
 * connection's lifetime: image, hotspot, or click-through colours can all
 * change as the user switches windows/apps). g_amirfb_cursor_generation
 * of 0 means "nothing captured yet" (very early boot) -- send nothing
 * rather than a still-empty placeholder. Called both from the full-frame
 * baseline path and every serve_connection loop iteration (below) so a
 * mid-session cursor change reaches the client promptly, matching the
 * unsolicited-update precedent already established for resize (#50). */
static void amirfb_maybe_send_cursor(struct conn *c)
{
    if (c->cursor_supported && g_amirfb_cursor_generation != 0 &&
        c->cursor_generation_sent != g_amirfb_cursor_generation)
        amirfb_send_cursor_rect(c);
}

/* issue #62: the idle "no Amiga screen active" splash, sent as one Raw
 * full-frame message instead of the (black) shadow buffer while
 * g_amirfb_board_active is still 0. Rendered a row at a time from
 * rfb_splash_render_row (native big-endian R5G6B5), then either sent raw
 * (R5G6B5 client) or converted per-row to the client's format -- same
 * two-branch shape as amirfb_send_shadow_rect. Always full-screen at the
 * connection's current (default) geometry; no cursor, no vsync bump (this
 * isn't real display content). Static row buffers, matching every other
 * send buffer in this file (stack is the 8KB NP_StackSize process stack). */
static void amirfb_send_splash(struct conn *c)
{
    static uint8_t splash_row[AMIRFB_MAX_WIDTH * 2];   /* native R5G6B5 */
    static uint8_t conv_row[AMIRFB_MAX_WIDTH * 4];     /* worst-case 32bpp */
    uint8_t hdr4[4];
    uint8_t rhdr[RFB_RECT_HEADER_LEN];
    uint16_t w = c->width, h = c->height;
    size_t bytespp = rfb_pixfmt_bytespp(&c->pixfmt);
    int native = rfb_pixfmt_is_r5g6b5(&c->pixfmt);
    uint16_t y;

    if (sock_write(c, hdr4, rfb_write_update_header(hdr4, 1)) < 0)
        return;
    if (sock_write(c, rhdr, rfb_write_rect_header(rhdr, 0, 0, w, h, RFB_ENC_RAW)) < 0)
        return;

    for (y = 0; y < h; y++) {
        rfb_splash_render_row(y, w, h, splash_row);
        if (native) {
            if (sock_write(c, splash_row, (size_t)w * 2) < 0)
                return;
        } else {
            rfb_pixfmt_convert_row(splash_row, w, &c->pixfmt, conv_row);
            if (sock_write(c, conv_row, (size_t)w * bytespp) < 0)
                return;
        }
    }
}

static void amirfb_send_full_frame(struct conn *c)
{
    /* issue #62: no real screen has opened on the board yet -- show the
     * idle splash rather than the black cleared arena, so a connecting
     * user can tell the driver is alive and waiting. */
    if (!g_amirfb_board_active) {
        amirfb_send_splash(c);
        c->showing_splash = 1;
        return;
    }
    c->showing_splash = 0;
    amirfb_send_content(c, 0, 0, c->width, c->height);
    amirfb_maybe_send_cursor(c);
    g_amirfb_vsync_bump_pending = 1;
}

/* Detects and handles an Amiga screen-mode switch happening mid-connection
 * (issue #13): the card hooks update g_amirfb_active_geometry
 * asynchronously (see amirfb_capture_active_geometry), so each loop
 * iteration compares it against this connection's own last-known
 * geometry. On a change:
 *
 *   1. Re-primes the dirty queue and tile-hash baseline at the new size,
 *      exactly like a fresh connection's own setup in serve_connection --
 *      anything queued against the OLD geometry is simply discarded, since
 *      the full frame about to be sent below is already a superset of it.
 *   2. Announces the new size via rfb_session_notify_resize(). Per
 *      docs/proposal.md, no rectangle at the old geometry may follow this
 *      announcement -- guaranteed by step 1 having already dropped
 *      anything stale, and by this function being called before
 *      amirfb_try_send_update() in the same loop iteration.
 *   3. If the client can be told (rfb_session_notify_resize returns 0),
 *      immediately follows with a full frame at the new geometry
 *      (unsolicited -- not waiting for a pending FramebufferUpdateRequest,
 *      matching every real-world server's handling of this
 *      out-of-band, asynchronous event) and clears any pending-request
 *      bookkeeping it just satisfied.
 *
 * Step 3's unsolicited send is a deliberate, reviewed deviation from RFC
 * 6143 §7.5 ("no unsolicited FramebufferUpdate" absent EnableContinuous-
 * Updates, which this server doesn't implement) -- see docs/proposal.md's
 * "Protocol scope" section and issue #50 for the full review and the
 * fully-compliant alternative (deferring until the next pending request)
 * that was considered and deliberately not adopted.
 *
 * Returns -1 if the client cannot be told (didn't advertise DesktopSize/
 * ExtendedDesktopSize) or the announcement's write failed -- either way
 * the caller must close the connection ("reconnect-after-mode-change",
 * docs/proposal.md): a client that doesn't know the framebuffer just
 * resized cannot be served correctly. Returns 0 otherwise (including
 * "no change to handle"). */
static int amirfb_handle_mode_switch(struct conn *c, rfb_session *sess)
{
    /* One read of the packed geometry (see amirfb_card.h), not two
     * separate global reads -- this used to read g_amirfb_active_width
     * and g_amirfb_active_height as two independent globals, which could
     * observe a torn pair (old width with new height, or vice versa) if
     * the card hooks' update landed in between the two reads. */
    ULONG geom = g_amirfb_active_geometry;
    uint16_t new_w = AMIRFB_GEOMETRY_WIDTH(geom);
    uint16_t new_h = AMIRFB_GEOMETRY_HEIGHT(geom);
    uint8_t new_bpp = (uint8_t)AMIRFB_GEOMETRY_BPP(geom);
    /* issue #63: the displayed screen's base is part of the change tuple
     * too -- two simultaneously-open screens of the SAME geometry (the
     * ScreenMode Prefs Test-with-current-mode case) differ only by base,
     * and missing that would keep serving the old screen's bytes. */
    const uint8_t *new_base = amirfb_snapshot_base(new_w, new_h, new_bpp);

    /* bpp compared too (issue #11 follow-up): the same resolution now
     * exists at both depths, so an 800x600 16-bit -> 800x600 8-bit
     * switch changes ONLY the format -- dimensions alone would miss it,
     * leaving this connection re-encoding 1-byte pen indices as if they
     * were 2-byte R5G6B5 (or vice versa). */
    if (new_w == c->width && new_h == c->height && new_bpp == c->native_bpp &&
        new_base == c->fb_base)
        return 0;

    dirty_queue_init(&g_dirty_queue);
    tile_hash_scan(new_base, (size_t)new_w * new_bpp, new_bpp,
                   new_w, new_h, g_tile_hashes, NULL, NULL);
    /* issue #66: the periodic chunked scan's cursor indexes the OLD
     * width's tile grid -- stale after a geometry change, so restart it
     * from the top rather than resuming at a now-meaningless position. */
    c->tile_scan_cursor = 0;

    /* A base-only switch (same w/h/bpp) must NOT announce a resize --
     * there's no size change to tell the client about, and RFC 6143 has
     * no "same-size resize" concept; the full frame below carries the
     * new screen's content on its own. */
    if (new_w != c->width || new_h != c->height || new_bpp != c->native_bpp) {
        if (rfb_session_notify_resize(sess, new_w, new_h) < 0)
            return -1;
    }

    c->width      = new_w;
    c->height     = new_h;
    c->native_bpp = new_bpp;
    c->fb_base    = new_base;
    amirfb_send_full_frame(c);
    c->pending_request      = 0;
    c->pending_incremental  = 0;
    c->first_update_pending = 0;
    return 0;
}

/* Encode one drained dirty_rec as its own complete, self-contained
 * FramebufferUpdate message (issue #36 -- previously the caller wrote one
 * shared header up front sized for exactly one rect per record, which
 * broke the moment a GENERIC/PALETTE record needed Hextile's multi-message
 * batching; a single dirty_rec is not reliably bounded below full-screen
 * size, see dirty_queue.c's own degrade-area check, which only applies
 * once coalescing has already started). FillRect/CopyRect synthesise
 * directly from the op record -- no pixel data read at all, always
 * exactly one small message; anything else re-encodes from the shadow
 * buffer via amirfb_send_content -- one message either way since issue
 * #75 (Raw always was; Hextile's strips now share one message too).
 *
 * Final defensive bounds check (issue #28): every producer-side push site
 * is now clamped against the active geometry at push time (see
 * amirfb_clamp_to_screen in amirfb_card.c), and every consumer-side
 * geometry read is now a single atomic load consistent with c->width/
 * c->height -- but the producer (card hooks) can run "sometimes at
 * interrupt time" with no lock, so a hook reading geometry for its own
 * clamp, getting preempted mid-computation by a DIFFERENT hook or
 * interrupt that changes the geometry, then resuming and pushing a
 * dirty_rec computed against the now-stale geometry it read earlier, is
 * not fully ruled out by any fix so far -- and dirty_queue_init()'s
 * catch-up (issue #28) can only discard what was ALREADY queued at the
 * moment it runs, not a push landing just after. Rather than chase an
 * ever-narrower race on the producer side, this is a structural backstop
 * on the consumer side: whatever a dirty_rec claims, never send bytes
 * describing a rect that doesn't fit what THIS client has actually been
 * told the desktop size is. Cheap (a few comparisons) and a no-op for
 * every legitimately-in-bounds record. */
static void amirfb_send_dirty_rec(struct conn *c, const dirty_rec *r)
{
    dirty_rec clamped = *r;

    if (clamped.x >= c->width || clamped.y >= c->height)
        return;
    if ((uint32_t)clamped.x + clamped.w > c->width)
        clamped.w = (uint16_t)(c->width - clamped.x);
    if ((uint32_t)clamped.y + clamped.h > c->height)
        clamped.h = (uint16_t)(c->height - clamped.y);
    if (clamped.w == 0 || clamped.h == 0)
        return;
    r = &clamped;

    switch (r->op) {
    case DIRTY_OP_FILLRECT:
        /* RFC 6143 only obliges a client to support Raw -- a client that
         * omitted RRE from SetEncodings would be within its rights to
         * reject it (issue #37). Degrading to the shadow-buffer re-encode
         * path is cheap and correct: the pixels are already right in the
         * framebuffer regardless of which wire encoding describes them,
         * since RRE here is purely a synthesis shortcut (no pixel read),
         * not the only way to represent this rect. */
        /* issue #11: r->color is a native pixel value in whatever format
         * was active when the FillRect happened -- for R5G6B5 that's a
         * value rfb_pixfmt_convert_pixel understands directly, but for a
         * CLUT screen it's really an 8-bit palette INDEX.
         *
         * CLUT fills deliberately re-encode from the shadow rather than
         * going through the palette LUT into RRE. RRE sends the colour
         * the fill drew, not what is there now, and that lost the screen
         * depth gadget on an 8-bit Workbench: Intuition refills the title
         * bar, then redraws the gadget without any hook seeing it. The
         * tile's hash ends up where it started, so the scan never resends
         * it. Re-encoding reads the finished pixels, and Hextile sends a
         * flat 16x16 tile in a few bytes anyway. */
        if (!c->rre_supported || c->native_bpp == 1) {
            amirfb_send_content(c, r->x, r->y, r->w, r->h);
            break;
        }
        {
            /* header + num-subrects(4) + up to 4 bytes/pixel. */
            uint8_t hdr[4];
            uint8_t buf[RFB_RECT_HEADER_LEN + 4 + 4];
            uint32_t color = rfb_pixfmt_convert_pixel((uint16_t)r->color, &c->pixfmt);
            size_t n = rfb_encode_rre_solid(buf, r->x, r->y, r->w, r->h, color, &c->pixfmt);
            if (sock_write(c, hdr, rfb_write_update_header(hdr, 1)) < 0)
                return;
            sock_write(c, buf, n);
        }
        break;
    case DIRTY_OP_COPYRECT:
        /* Same reasoning as FillRect above -- CopyRect is a synthesis
         * shortcut too (no pixel read from either the source or
         * destination), and the destination pixels are already correct
         * in the shadow framebuffer (the card's *Default renderer already
         * performed the real blit), so re-encoding the destination rect
         * from the shadow is a fully correct fallback, not an
         * approximation. */
        /* The destination (r->x/y/w/h) was already validated against
         * c->width/c->height by the clamp above this switch, but the
         * SOURCE (r->src_x/src_y) hasn't been -- and the producer-side
         * validation added in amirfb_card.c's AmirfbBlitRect is a
         * defence, not a proof: same backstop reasoning as the clamp
         * above (issue #28, independent review). Fall back to the
         * always-correct re-encode-from-shadow path if the source
         * doesn't fit either. */
        if (!c->copyrect_supported ||
            (uint32_t)r->src_x + r->w > c->width ||
            (uint32_t)r->src_y + r->h > c->height) {
            amirfb_send_content(c, r->x, r->y, r->w, r->h);
            break;
        }
        {
            uint8_t hdr[4];
            uint8_t buf[RFB_RECT_HEADER_LEN + 4];
            size_t n = rfb_encode_copyrect(buf, r->x, r->y, r->w, r->h, r->src_x, r->src_y);
            if (sock_write(c, hdr, rfb_write_update_header(hdr, 1)) < 0)
                return;
            sock_write(c, buf, n);
        }
        break;
    case DIRTY_OP_GENERIC:
    case DIRTY_OP_PALETTE:
    default:
        amirfb_send_content(c, r->x, r->y, r->w, r->h);
        break;
    }
}

/* Drains the dirty queue (or takes the full-screen-dirty flag) and sends
 * whatever's pending as one or more FramebufferUpdate messages (issue #36:
 * a Hextile re-encode may batch into several), if there's an unanswered
 * request to satisfy. Called after every wake-up in
 * serve_connection's loop -- both client-request-driven (bytes arrived)
 * and dirty-signal-driven (a card hook pushed something) -- so it's a
 * cheap no-op check the rest of the time.
 *
 * Deliberately ignores the client-specified sub-rect in
 * FramebufferUpdateRequest (x/y/w/h) for now: always answers with
 * everything currently dirty, or the whole screen. Honouring a partial
 * request is a possible future refinement, not required for correctness
 * (a client asking for less than the whole screen still gets a valid,
 * if slightly wasteful, superset). */
static void amirfb_try_send_update(struct conn *c)
{
    dirty_rec recs[DIRTY_QUEUE_CAPACITY];
    size_t n;
    int full;

    if (!c->pending_request)
        return;

    if (c->first_update_pending) {
        /* New connection: no prior frame to diff against, regardless of
         * what the dirty queue (shared across connections) thinks. */
        amirfb_send_full_frame(c);
        c->first_update_pending = 0;
        c->pending_request = 0;
        return;
    }

    full = dirty_queue_take_full_screen(&g_dirty_queue);
    n = full ? 0 : dirty_queue_pop(&g_dirty_queue, recs, DIRTY_QUEUE_CAPACITY);

    if (!full && n == 0) {
        if (!c->pending_incremental) {
            /* Client wants a fresh frame right now regardless of dirty
             * state (RFC 6143: non-incremental means "send everything"). */
            amirfb_send_full_frame(c);
            c->pending_request = 0;
        }
        /* incremental + nothing dirty: leave the request pending and wait
         * for the next wake-up (client bytes or a dirty signal) rather
         * than answer with an empty/wasted update. */
        return;
    }

    if (full) {
        amirfb_send_full_frame(c);
    } else {
        /* No shared header/nrects here (issue #36) -- each drained record
         * sends itself as one or more complete, self-contained messages
         * via amirfb_send_dirty_rec, since a GENERIC/PALETTE record's
         * Hextile re-encode may need more than one. */
        size_t i;
        for (i = 0; i < n; i++)
            amirfb_send_dirty_rec(c, &recs[i]);
        /* issue #33: one bump per drained batch, not per rect -- this is a
         * pacing signal for "did a real update cycle just complete", not a
         * count of how many rects it contained. */
        g_amirfb_vsync_bump_pending = 1;
    }
    c->pending_request = 0;
}

static void on_update_request(void *ctx, int incremental, uint16_t x,
                              uint16_t y, uint16_t w, uint16_t h)
{
    struct conn *c = ctx;
    (void)x; (void)y; (void)w; (void)h;

    c->pending_request     = 1;
    c->pending_incremental = incremental;
}

/* ---- input.device: pointer injection (P2, issue #7) ---------------------
 *
 * input.device's documented synthetic-injection path (IND_WRITEEVENT) only
 * accepts IECLASS_RAWKEY/IECLASS_RAWMOUSE (autodocs are explicit about
 * this), and RAWMOUSE motion is relative-delta only -- there is no
 * absolute-position injection command. IECLASS_NEWPOINTERPOS/IESUBCLASS_
 * PIXEL looks tailor-made (it even carries a Screen* and pixel X/Y) but
 * it's an *input handler chain* event type, not something IND_WRITEEVENT
 * accepts as a command payload -- a driver could emit it as a real
 * hardware input source, but not inject it as a synthetic client event.
 *
 * So: read IntuitionBase->MouseX/MouseY (screen-independent, absolute
 * across the whole View, present since the earliest Intuition -- no
 * version gate) as ground truth each time, compute the relative delta to
 * the client's requested absolute position, and inject exactly one
 * RAWMOUSE event. Re-reading the authoritative position on every event
 * (rather than accumulating our own dead-reckoning across the session)
 * avoids drift entirely. Phase 2 scope: our board's screen is assumed to
 * be the frontmost/only screen, so RFB (x,y) maps directly onto View
 * coordinates with no per-screen offset.
 *
 * Button qualifier bits reflect full current state on every event (per
 * <devices/inputevent.h>); ie_Code flags a transition on this specific
 * event (down/up), or IECODE_NOBUTTON for a pure-motion event. RFB's
 * button mask: bit0 left, bit1 middle, bit2 right (standard RFB
 * convention) -- bits 3/4 (wheel) are deliberately not handled: there is
 * no NDK-documented wheel convention (it's a de facto, driver-specific
 * thing on real Amigas), so inventing one here would be unfounded
 * guessing rather than a real standard. */
static struct MsgPort *g_input_port;
static struct IOStdReq *g_input_req;

static void amirfb_input_open(void)
{
    if (!IntuitionBase)
        IntuitionBase = (struct IntuitionBase *)OpenLibrary((STRPTR)"intuition.library", 37);
    if (!IntuitionBase) {
        KPrintF((CONST_STRPTR)"amirfb: amirfb_input_open: intuition.library open failed\n");
        return;
    }

    g_input_port = CreateMsgPort();
    if (!g_input_port) {
        KPrintF((CONST_STRPTR)"amirfb: amirfb_input_open: CreateMsgPort failed\n");
        return;
    }
    g_input_req = (struct IOStdReq *)CreateIORequest(g_input_port, sizeof(struct IOStdReq));
    if (!g_input_req) {
        KPrintF((CONST_STRPTR)"amirfb: amirfb_input_open: CreateIORequest failed\n");
        return;
    }
    if (OpenDevice((STRPTR)"input.device", 0, (struct IORequest *)g_input_req, 0) != 0) {
        KPrintF((CONST_STRPTR)"amirfb: amirfb_input_open: OpenDevice(input.device) failed\n");
        DeleteIORequest((struct IORequest *)g_input_req);
        g_input_req = NULL;
        return;
    }
}

static void amirfb_send_rawmouse(WORD dx, WORD dy, UWORD qualifier, UWORD code)
{
    struct InputEvent ie;

    if (!g_input_req)
        return;

    memset(&ie, 0, sizeof(ie));
    ie.ie_Class     = IECLASS_RAWMOUSE;
    ie.ie_Qualifier = qualifier;
    ie.ie_Code      = code;
    ie.ie_X         = dx;
    ie.ie_Y         = dy;

    g_input_req->io_Command = IND_WRITEEVENT;
    g_input_req->io_Length  = sizeof(ie);
    g_input_req->io_Data    = (APTR)&ie;
    DoIO((struct IORequest *)g_input_req);
    if (g_input_req->io_Error)
        KPrintF((CONST_STRPTR)"amirfb: amirfb_send_rawmouse: io_Error=%ld dx=%ld dy=%ld q=%lx code=%lx\n",
                (LONG)g_input_req->io_Error, (LONG)dx, (LONG)dy, (LONG)qualifier, (LONG)code);
}

/* ---- clipboard.device: inbound paste (issue #79 increment 1) ------------
 *
 * ClientCutText -> IFF FTXT -> clipboard.device unit 0, per the RKRM
 * Devices clipboard chapter's own CBWriteFTXT pattern: a CMD_WRITE
 * sequence (FORM/len/FTXT/CHRS/len header, then the text, then a pad
 * byte for odd lengths) followed by CMD_UPDATE, all synchronous DoIO
 * from this task -- fast per the RKRM's "be fast, other tasks can't use
 * the unit while you're writing" rule (the data is already in RAM and
 * bounded by AMIRFB_CUT_TEXT_MAX). Unit 0 is the convention; the RKRM's
 * "never write unit 0 unless the user requests it (e.g. selecting COPY
 * or CUT)" is satisfied here: a ClientCutText IS the user's copy
 * gesture, just performed on the client end.
 *
 * Outbound (Amiga -> client, CBD_CHANGEHOOK) is increment 2, not here.
 * ExtendedClipboard is deliberately unsupported (rfb_session.c skips its
 * negative-length messages); we never advertise the pseudo-encoding.
 *
 * Opened once at task startup like input.device -- non-fatal if it
 * fails: pastes just no-op (on_cut_text checks g_clip_req). */
static struct MsgPort *g_clip_port;
static struct IOClipReq *g_clip_req;

/* 16KB cap (see issue #79's sizing note): larger pastes are dropped
 * WHOLE by rfb_session (never truncated -- a silently-cut-short paste
 * is worse than no paste). Static, like every other buffer here (the
 * process stack is 8KB). */
#define AMIRFB_CUT_TEXT_MAX 16384
static uint8_t g_cut_text_buf[AMIRFB_CUT_TEXT_MAX];

static void amirfb_clipboard_open(void)
{
    g_clip_port = CreateMsgPort();
    if (!g_clip_port) {
        KPrintF((CONST_STRPTR)"amirfb: amirfb_clipboard_open: CreateMsgPort failed\n");
        return;
    }
    g_clip_req = (struct IOClipReq *)CreateIORequest(g_clip_port,
                                                     sizeof(struct IOClipReq));
    if (!g_clip_req) {
        KPrintF((CONST_STRPTR)"amirfb: amirfb_clipboard_open: CreateIORequest failed\n");
        return;
    }
    if (OpenDevice((STRPTR)"clipboard.device", 0,
                   (struct IORequest *)g_clip_req, 0) != 0) {
        KPrintF((CONST_STRPTR)"amirfb: amirfb_clipboard_open: OpenDevice failed -- "
                "client pastes will be ignored\n");
        DeleteIORequest((struct IORequest *)g_clip_req);
        g_clip_req = NULL;
    }
}

static int amirfb_clip_write(const uint8_t *data, ULONG len)
{
    g_clip_req->io_Command = CMD_WRITE;
    g_clip_req->io_Data    = (STRPTR)data;
    g_clip_req->io_Length  = (LONG)len;
    DoIO((struct IORequest *)g_clip_req);
    return g_clip_req->io_Error ? -1 : 0;
}

static void amirfb_clipboard_write_ftxt(const uint8_t *text, size_t len)
{
    uint8_t hdr[20];
    static const uint8_t pad = 0;
    uint32_t padded = (uint32_t)((len + 1) & ~(size_t)1);

    if (!g_clip_req)
        return;

    /* FORM <4+8+padded> FTXT CHRS <len> -- big-endian IFF, so the
     * rfb_put helpers are exactly right here too. */
    memcpy(hdr + 0, "FORM", 4);
    rfb_put_u32(hdr + 4, 4 + 8 + padded);
    memcpy(hdr + 8, "FTXT", 4);
    memcpy(hdr + 12, "CHRS", 4);
    rfb_put_u32(hdr + 16, (uint32_t)len);

    g_clip_req->io_Offset = 0;
    g_clip_req->io_Error  = 0;
    g_clip_req->io_ClipID = 0;

    if (amirfb_clip_write(hdr, sizeof(hdr)) < 0 ||
        amirfb_clip_write(text, (ULONG)len) < 0 ||
        (len & 1 && amirfb_clip_write(&pad, 1) < 0)) {
        KPrintF((CONST_STRPTR)"amirfb: clipboard write failed, io_Error=%ld\n",
                (LONG)g_clip_req->io_Error);
        return;
    }

    g_clip_req->io_Command = CMD_UPDATE;
    DoIO((struct IORequest *)g_clip_req);
    if (g_clip_req->io_Error)
        KPrintF((CONST_STRPTR)"amirfb: clipboard CMD_UPDATE failed, io_Error=%ld\n",
                (LONG)g_clip_req->io_Error);
}

static void on_cut_text(void *ctx, const uint8_t *text, size_t len)
{
    /* text always points at g_cut_text_buf (cfg.cut_text_buf), so the
     * CR/NUL strip can compact in place: RFC 6143 mandates bare-LF text
     * with no NULs, but real clients aren't uniformly obedient, and
     * stray CRs paste as visible garbage in an Amiga editor. */
    uint8_t *buf = (uint8_t *)text;
    size_t r, w = 0;

    (void)ctx;

    for (r = 0; r < len; r++) {
        if (buf[r] != '\r' && buf[r] != '\0')
            buf[w++] = buf[r];
    }
    if (w == 0)
        return;
    amirfb_clipboard_write_ftxt(buf, w);
}

/* Per-connection: reset in serve_connection for each new client so a
 * fresh session doesn't inherit a stale button-transition baseline. */
static UBYTE g_last_buttons;

static void on_pointer(void *ctx, uint8_t buttons, uint16_t x, uint16_t y)
{
    UWORD qualifier = 0;
    WORD dx = 0, dy = 0;
    UBYTE changed;

    (void)ctx;

    if (!g_input_req)
        return;

    if (buttons & 0x01) qualifier |= IEQUALIFIER_LEFTBUTTON;
    if (buttons & 0x02) qualifier |= IEQUALIFIER_MIDBUTTON;
    if (buttons & 0x04) qualifier |= IEQUALIFIER_RBUTTON;

    if (IntuitionBase) {
        LONG lock = LockIBase(0);
        dx = (WORD)((WORD)x - IntuitionBase->MouseX);
        dy = (WORD)((WORD)y - IntuitionBase->MouseY);
        UnlockIBase(lock);
    }

    changed = buttons ^ g_last_buttons;
    if (!changed) {
        if (dx || dy)
            amirfb_send_rawmouse(dx, dy, qualifier, IECODE_NOBUTTON);
        return;
    }

    /* One event per transitioning button, each carrying the final
     * qualifier state; the position delta is only applied once (on the
     * first emitted event) to avoid moving the pointer multiple times
     * for a single PointerEvent that changed both position and buttons. */
    if (changed & 0x01) {
        amirfb_send_rawmouse(dx, dy, qualifier,
            (buttons & 0x01) ? IECODE_LBUTTON : (IECODE_LBUTTON | IECODE_UP_PREFIX));
        dx = dy = 0;
    }
    if (changed & 0x02) {
        amirfb_send_rawmouse(dx, dy, qualifier,
            (buttons & 0x02) ? IECODE_MBUTTON : (IECODE_MBUTTON | IECODE_UP_PREFIX));
        dx = dy = 0;
    }
    if (changed & 0x04) {
        amirfb_send_rawmouse(dx, dy, qualifier,
            (buttons & 0x04) ? IECODE_RBUTTON : (IECODE_RBUTTON | IECODE_UP_PREFIX));
        dx = dy = 0;
    }

    g_last_buttons = buttons;
}

/* ---- keyboard injection: the "automatic" + "fixed" layers (P2, issue #8)
 *
 * Per docs/proposal.md "Keyboard translation and remapping": RFB KeyEvent
 * carries an X11 keysym (already processed through the client OS's
 * layout), which a fixed keysym->rawkey table can't handle for printable
 * characters -- it'd break whenever the client's layout and the Amiga's
 * active keymap disagree. So:
 *
 *   1. automatic layer: printable keysyms (<= 0xFF, matching Latin-1 1:1
 *      per X11 convention) go through keymap.library's MapANSI(), which
 *      inverts a character into the rawkey+qualifier pairs that produce
 *      it under whatever keymap is actually active -- self-adapting,
 *      confirmed real (V36+, well within our floor) and confirmed to work
 *      in exactly this direction (the opposite of MapRawKey()).
 *   2. fixed layer: non-printables (cursor keys, F-keys, Return/Esc/Tab/
 *      Delete/BackSpace, Help) and the modifier keys themselves have a
 *      static keysym->rawkey table -- these are keymap-independent by
 *      construction (Amiga raw keycodes are physical-position codes, not
 *      character codes), so no MapANSI() lookup applies.
 *
 * The user remap table (proposal's third layer, consulted first) is not
 * implemented yet -- its file format is a Phase 2/8 design question with
 * no consumer until the Phase 4 capture-mode editor exists to write one,
 * so building the runtime now would just be dead code. Not a regression:
 * every keysym this layer would need to override already works via 1/2.
 *
 * Client Super_L/Super_R (0xFFEB/0xFFEC) fold into the fixed table as
 * left/right Amiga -- proposal describes this as a remap-table default,
 * but with no remap table yet, a real keyboard has no other way to reach
 * the Amiga key at all, so it's pulled forward here rather than dropped.
 *
 * Real down/up semantics, not a synthesized instant tap: a client
 * KeyDown presses the qualifier(s) MapANSI/the fixed table says are
 * needed (refcounted, since e.g. two different held keys could both
 * want Shift) plus the main rawkey, and holds them; auto-repeat (the
 * client re-sending KeyDown without a KeyUp between) just re-sends the
 * main rawkey-down, since the qualifiers are already down. KeyUp releases
 * the main rawkey and decrements the qualifier refcounts, only actually
 * releasing a qualifier once nothing else held still needs it.
 */

/* Amiga raw keycodes (devices/keymap.h) for keys with no character --
 * keymap-independent by construction, confirmed against real NDK headers. */
#define AMIGA_RAWKEY_BACKSPACE  0x41
#define AMIGA_RAWKEY_TAB        0x42
#define AMIGA_RAWKEY_RETURN     0x44
#define AMIGA_RAWKEY_ESCAPE     0x45
#define AMIGA_RAWKEY_DELETE     0x46
#define AMIGA_RAWKEY_UP         0x4C
#define AMIGA_RAWKEY_DOWN       0x4D
#define AMIGA_RAWKEY_RIGHT      0x4E
#define AMIGA_RAWKEY_LEFT       0x4F
#define AMIGA_RAWKEY_F1         0x50   /* F1..F10 contiguous through 0x59 */
#define AMIGA_RAWKEY_HELP       0x5F
#define AMIGA_RAWKEY_LSHIFT     0x60
#define AMIGA_RAWKEY_RSHIFT     0x61
#define AMIGA_RAWKEY_CAPSLOCK   0x62
#define AMIGA_RAWKEY_CTRL       0x63   /* left and right Ctrl share this code */
#define AMIGA_RAWKEY_LALT       0x64
#define AMIGA_RAWKEY_RALT       0x65
#define AMIGA_RAWKEY_LAMIGA     0x66
#define AMIGA_RAWKEY_RAMIGA     0x67

/* X11 keysyms (keysymdef.h) this fixed table handles -- verified against
 * the real header, not recalled from memory. */
#define XK_BackSpace  0xFF08u
#define XK_Tab        0xFF09u
#define XK_Return     0xFF0Du
#define XK_Escape     0xFF1Bu
#define XK_Delete     0xFFFFu
#define XK_Left       0xFF51u
#define XK_Up         0xFF52u
#define XK_Right      0xFF53u
#define XK_Down       0xFF54u
#define XK_F1         0xFFBEu  /* F1..F10 contiguous through 0xFFC7 */
#define XK_F10        0xFFC7u
#define XK_Help       0xFF6Au
#define XK_Shift_L    0xFFE1u
#define XK_Shift_R    0xFFE2u
#define XK_Control_L  0xFFE3u
#define XK_Control_R  0xFFE4u
#define XK_Caps_Lock  0xFFE5u
#define XK_Alt_L      0xFFE9u
#define XK_Alt_R      0xFFEAu
#define XK_Super_L    0xFFEBu
#define XK_Super_R    0xFFECu

struct fixed_key_map { uint32_t keysym; UBYTE rawkey; };
static const struct fixed_key_map g_fixed_keys[] = {
    { XK_BackSpace,  AMIGA_RAWKEY_BACKSPACE },
    { XK_Tab,        AMIGA_RAWKEY_TAB       },
    { XK_Return,     AMIGA_RAWKEY_RETURN    },
    { XK_Escape,     AMIGA_RAWKEY_ESCAPE    },
    { XK_Delete,     AMIGA_RAWKEY_DELETE    },
    { XK_Left,       AMIGA_RAWKEY_LEFT      },
    { XK_Up,         AMIGA_RAWKEY_UP        },
    { XK_Right,      AMIGA_RAWKEY_RIGHT     },
    { XK_Down,       AMIGA_RAWKEY_DOWN      },
    { XK_Help,       AMIGA_RAWKEY_HELP      },
    { XK_Shift_L,    AMIGA_RAWKEY_LSHIFT    },
    { XK_Shift_R,    AMIGA_RAWKEY_RSHIFT    },
    { XK_Control_L,  AMIGA_RAWKEY_CTRL      },
    { XK_Control_R,  AMIGA_RAWKEY_CTRL      },
    { XK_Caps_Lock,  AMIGA_RAWKEY_CAPSLOCK  },
    { XK_Alt_L,      AMIGA_RAWKEY_LALT      },
    { XK_Alt_R,      AMIGA_RAWKEY_RALT      },
    { XK_Super_L,    AMIGA_RAWKEY_LAMIGA    },
    { XK_Super_R,    AMIGA_RAWKEY_RAMIGA    },
};

/* Qualifier bits MapANSI() can ask us to synthesize, and the rawkey that
 * produces each. CAPSLOCK is a toggle read from the keymap, not something
 * a driver presses per-character, so it's deliberately not here. */
static const struct { UWORD bit; UBYTE rawkey; } g_qualifier_keys[] = {
    { IEQUALIFIER_LSHIFT,   AMIGA_RAWKEY_LSHIFT },
    { IEQUALIFIER_RSHIFT,   AMIGA_RAWKEY_RSHIFT },
    { IEQUALIFIER_CONTROL,  AMIGA_RAWKEY_CTRL   },
    { IEQUALIFIER_LALT,     AMIGA_RAWKEY_LALT   },
    { IEQUALIFIER_RALT,     AMIGA_RAWKEY_RALT   },
    { IEQUALIFIER_LCOMMAND, AMIGA_RAWKEY_LAMIGA },
    { IEQUALIFIER_RCOMMAND, AMIGA_RAWKEY_RAMIGA },
};
#define AMIRFB_NUM_QUALIFIER_KEYS \
    (sizeof(g_qualifier_keys) / sizeof(g_qualifier_keys[0]))

static UBYTE g_qualifier_holds[AMIRFB_NUM_QUALIFIER_KEYS]; /* refcounts */

#define AMIRFB_MAX_HELD_KEYS 16
#define AMIRFB_MAX_PAIRS_PER_KEY 3  /* MapANSI: up to 2 dead-key prefixes + final */

struct held_key {
    uint32_t keysym;
    int in_use;
    int npairs;
    UBYTE codes[AMIRFB_MAX_PAIRS_PER_KEY];
    UWORD quals[AMIRFB_MAX_PAIRS_PER_KEY];
};
static struct held_key g_held_keys[AMIRFB_MAX_HELD_KEYS];

/* Current combined state of every qualifier we've pressed and not yet
 * released, kept in sync by amirfb_qualifier_hold/_release below. Every
 * injected event -- including the qualifier presses themselves -- must
 * carry this in ie_Qualifier: a synthetic key event's qualifier field is
 * how the OS knows a modifier was held *at the moment of that keypress*
 * (e.g. MapRawKey/console translation reads it to decide upper- vs
 * lower-case), not just whatever we happen to pass as an argument.
 * Leaving it at 0 unconditionally was a real bug caught live: injecting
 * Shift-down then 'e'-down with ie_Qualifier=0 on both typed a lowercase
 * "echo" instead of "ECHO", since nothing told the OS Shift was down
 * during the 'e' keypress itself. */
static UWORD g_current_qualifier_mask;

static void amirfb_send_rawkey(UBYTE code, UBYTE up)
{
    struct InputEvent ie;

    if (!g_input_req)
        return;

    memset(&ie, 0, sizeof(ie));
    ie.ie_Class     = IECLASS_RAWKEY;
    ie.ie_Code      = up ? (code | IECODE_UP_PREFIX) : code;
    ie.ie_Qualifier = g_current_qualifier_mask;

    g_input_req->io_Command = IND_WRITEEVENT;
    g_input_req->io_Length  = sizeof(ie);
    g_input_req->io_Data    = (APTR)&ie;
    DoIO((struct IORequest *)g_input_req);
    if (g_input_req->io_Error)
        KPrintF((CONST_STRPTR)"amirfb: amirfb_send_rawkey: io_Error=%ld code=%lx up=%ld\n",
                (LONG)g_input_req->io_Error, (LONG)code, (LONG)up);
}

static void amirfb_qualifier_hold(UWORD qualifier)
{
    size_t i;
    for (i = 0; i < AMIRFB_NUM_QUALIFIER_KEYS; i++) {
        if (!(qualifier & g_qualifier_keys[i].bit))
            continue;
        if (g_qualifier_holds[i]++ == 0) {
            g_current_qualifier_mask |= g_qualifier_keys[i].bit;
            amirfb_send_rawkey(g_qualifier_keys[i].rawkey, 0);
        }
    }
}

static void amirfb_qualifier_release(UWORD qualifier)
{
    size_t i;
    for (i = 0; i < AMIRFB_NUM_QUALIFIER_KEYS; i++) {
        if (!(qualifier & g_qualifier_keys[i].bit))
            continue;
        if (g_qualifier_holds[i] > 0 && --g_qualifier_holds[i] == 0) {
            amirfb_send_rawkey(g_qualifier_keys[i].rawkey, 1);
            g_current_qualifier_mask &= (UWORD)~g_qualifier_keys[i].bit;
        }
    }
}

static struct held_key *amirfb_find_held(uint32_t keysym)
{
    int i;
    for (i = 0; i < AMIRFB_MAX_HELD_KEYS; i++)
        if (g_held_keys[i].in_use && g_held_keys[i].keysym == keysym)
            return &g_held_keys[i];
    return NULL;
}

static struct held_key *amirfb_alloc_held(uint32_t keysym)
{
    int i;
    for (i = 0; i < AMIRFB_MAX_HELD_KEYS; i++) {
        if (!g_held_keys[i].in_use) {
            g_held_keys[i].in_use = 1;
            g_held_keys[i].keysym = keysym;
            g_held_keys[i].npairs = 0;
            return &g_held_keys[i];
        }
    }
    return NULL;   /* more distinct keys held at once than we track -- drop */
}

static void on_key(void *ctx, int down, uint32_t keysym)
{
    struct held_key *hk;
    size_t i;

    (void)ctx;

    if (!g_input_req)
        return;

    hk = amirfb_find_held(keysym);

    if (down) {
        if (hk) {
            /* Auto-repeat: qualifiers already held, just re-strike each
             * pair's main rawkey (proposal: pass repeat through as
             * repeated key-down events, don't layer our own repeat). */
            for (i = 0; i < (size_t)hk->npairs; i++)
                amirfb_send_rawkey(hk->codes[i], 0);
            return;
        }

        hk = amirfb_alloc_held(keysym);
        if (!hk)
            return;

        {
            const struct fixed_key_map *fixed = NULL;
            size_t j;

            for (j = 0; j < sizeof(g_fixed_keys) / sizeof(g_fixed_keys[0]); j++) {
                if (g_fixed_keys[j].keysym == keysym) {
                    fixed = &g_fixed_keys[j];
                    break;
                }
            }

            if (fixed) {
                hk->codes[0] = fixed->rawkey;
                hk->quals[0] = 0;
                hk->npairs = 1;
            } else if (keysym <= 0xFFu && KeymapBase) {
                UBYTE ansi = (UBYTE)keysym;
                UBYTE pairs[AMIRFB_MAX_PAIRS_PER_KEY * 2];
                LONG n = MapANSI((CONST_STRPTR)&ansi, 1, (STRPTR)pairs,
                                 sizeof(pairs), NULL);
                LONG p;

                if (n <= 0) {
                    /* Ungeneratable under the current keymap -- drop
                     * (proposal: optional screen flash, not yet done). */
                    hk->in_use = 0;
                    return;
                }
                if (n > AMIRFB_MAX_PAIRS_PER_KEY)
                    n = AMIRFB_MAX_PAIRS_PER_KEY;
                for (p = 0; p < n; p++) {
                    hk->codes[p] = pairs[p * 2];
                    hk->quals[p] = pairs[p * 2 + 1];
                }
                hk->npairs = (int)n;
            } else {
                /* No fixed mapping, not in the printable range, and no
                 * remap table yet -- nothing we can do with it. */
                hk->in_use = 0;
                return;
            }
        }

        for (i = 0; i < (size_t)hk->npairs; i++) {
            amirfb_qualifier_hold(hk->quals[i]);
            amirfb_send_rawkey(hk->codes[i], 0);
        }
    } else {
        if (!hk)
            return;   /* up with no matching down -- nothing to release */

        for (i = 0; i < (size_t)hk->npairs; i++) {
            amirfb_send_rawkey(hk->codes[i], 1);
            amirfb_qualifier_release(hk->quals[i]);
        }
        hk->in_use = 0;
    }
}

/* Sweeps every key/qualifier/button this connection left held and injects
 * the matching release -- called on every exit path from serve_connection's
 * loop (issue #40). A client that disconnects mid-keypress (network drop,
 * viewer killed) never sends the KeyUp/ButtonUp that would normally get
 * here via on_key/on_pointer, so without this the Amiga is left with keys
 * logically held (e.g. a stuck Shift) until unrelated local input clears
 * it -- the per-connection resets at the top of the next serve_connection
 * only clear our own bookkeeping, never the OS-side key state. Mirrors
 * on_key's own up-path and on_pointer's own button-transition path exactly,
 * just for every held item at once rather than one just-received event.
 *
 * Live-verified (2026-07-26, amiberry): a KeyEvent-down for Shift with no
 * matching up, followed by an abrupt RST disconnect (not a clean FIN, to
 * genuinely simulate a crashed/killed viewer), produced exactly one
 * released held-key entry on the next wake-up; a PointerEvent-down for
 * the left button under the same abrupt-disconnect treatment was
 * correctly seen as a held button. Both released cleanly with no crash
 * and no effect on the next connection. */
static void amirfb_release_all_held(void)
{
    int i;

    for (i = 0; i < AMIRFB_MAX_HELD_KEYS; i++) {
        struct held_key *hk = &g_held_keys[i];
        size_t j;

        if (!hk->in_use)
            continue;
        for (j = 0; j < (size_t)hk->npairs; j++) {
            amirfb_send_rawkey(hk->codes[j], 1);
            amirfb_qualifier_release(hk->quals[j]);
        }
        hk->in_use = 0;
    }

    if (g_last_buttons & 0x01)
        amirfb_send_rawmouse(0, 0, 0, IECODE_LBUTTON | IECODE_UP_PREFIX);
    if (g_last_buttons & 0x02)
        amirfb_send_rawmouse(0, 0, 0, IECODE_MBUTTON | IECODE_UP_PREFIX);
    if (g_last_buttons & 0x04)
        amirfb_send_rawmouse(0, 0, 0, IECODE_RBUTTON | IECODE_UP_PREFIX);
    g_last_buttons = 0;
}

/* VNC Authentication's challenge just needs to never repeat within this
 * process's lifetime (replay prevention) -- it doesn't need to be
 * cryptographically unpredictable, since the scheme's own security
 * ceiling is already a password-derived 56-bit DES key (see rfb_session.h's
 * fill_random doc comment). A monotonic counter guarantees the first
 * property; FindTask()/a stack address add some per-boot variation on
 * top, all fed through a simple LCG to spread across the buffer -- no
 * new library opens needed for any of it. */
static ULONG g_random_counter;

static void amirfb_fill_random(void *ctx, uint8_t *buf, size_t len)
{
    ULONG seed;
    size_t i;

    (void)ctx;
    g_random_counter++;
    seed = g_random_counter ^ (ULONG)FindTask(NULL) ^ (ULONG)&seed;

    for (i = 0; i < len; i++) {
        seed = seed * 1103515245UL + 12345UL;
        buf[i] = (uint8_t)(seed >> 16);
    }
}

/* Auth outcome of one connection, for the accept loop's rate limiting
 * (issue #41) -- distinct from "connection ended" alone, since a
 * connection can end for many unrelated reasons without ever attempting
 * auth (no password configured, client hung up early, an unrelated
 * protocol error). */
#define AMIRFB_CONN_AUTH_NONE   0  /* no auth attempted this connection */
#define AMIRFB_CONN_AUTH_FAILED 1  /* VNC Authentication rejected */
#define AMIRFB_CONN_AUTH_OK     2  /* VNC Authentication accepted */

/* Returns one of the AMIRFB_CONN_AUTH_* values above. */
static int serve_connection(int fd)
{
    struct conn c;
    rfb_session sess;
    rfb_session_cfg cfg;
    rfb_session_ops ops;
    uint8_t buf[256];
    long n;
    /* Whatever mode is active right now (issue #29) -- read once here,
     * as a single read of the packed geometry (see amirfb_card.h) rather
     * than two separate global reads, and reused for BOTH cfg.width/height
     * (the ServerInit dimensions) and c.width/height (this connection's
     * own tracked geometry) below so the two can never disagree with each
     * other even if a mode switch lands between setting one and the
     * other. A mode switch mid-connection is handled by
     * amirfb_handle_mode_switch() in the loop below (issue #13), which
     * announces the change via rfb_session_notify_resize() rather than
     * anything read here needing to track it live. */
    ULONG init_geom = g_amirfb_active_geometry;

    memset(&cfg, 0, sizeof(cfg));
    cfg.width  = AMIRFB_GEOMETRY_WIDTH(init_geom);
    cfg.height = AMIRFB_GEOMETRY_HEIGHT(init_geom);
    rfb_pixfmt_r5g6b5(&cfg.pixfmt);
    cfg.name     = "AmiRFB";
    cfg.name_len = 6;
    /* Empty means "not configured" -- rfb_session.c's has_password()
     * treats NULL and "" identically, so passing this unconditionally
     * (rather than NULL-if-empty) is fine. */
    cfg.password = g_amirfb_password;
    /* issue #79: ClientCutText payloads collect here; oversized pastes
     * are dropped whole by the session (see on_cut_text's contract). */
    cfg.cut_text_buf = g_cut_text_buf;
    cfg.cut_text_cap = sizeof(g_cut_text_buf);

    memset(&ops, 0, sizeof(ops));
    ops.write               = sock_write;
    ops.on_update_request   = on_update_request;
    ops.on_pointer          = on_pointer;
    ops.on_set_pixel_format = on_set_pixel_format;
    ops.on_key              = on_key;
    ops.on_encodings        = on_encodings;
    ops.fill_random         = amirfb_fill_random;
    ops.on_cut_text         = on_cut_text;

    g_last_buttons = 0;
    memset(g_held_keys, 0, sizeof(g_held_keys));
    memset(g_qualifier_holds, 0, sizeof(g_qualifier_holds));
    g_current_qualifier_mask = 0;

    c.fd = fd;
    c.pending_request     = 0;
    c.pending_incremental = 0;
    c.first_update_pending = 1;
    c.cursor_generation_sent = 0;
    c.showing_splash       = 0;
    c.cursor_supported     = 0;
    /* These three were previously left as stack garbage until the
     * client's SetEncodings message is processed (on_encodings sets
     * them, but only from then on) -- found in an independent review
     * (issue #28): any send path reached before that point (e.g. a
     * client sending an early FramebufferUpdateRequest before
     * SetEncodings, which nothing here enforces against) would consult
     * uninitialized memory to decide which encoding to use. */
    c.hextile_supported    = 0;
    c.rre_supported        = 0;
    c.copyrect_supported   = 0;
    c.width      = AMIRFB_GEOMETRY_WIDTH(init_geom);
    c.height     = AMIRFB_GEOMETRY_HEIGHT(init_geom);
    c.native_bpp = (uint8_t)AMIRFB_GEOMETRY_BPP(init_geom);
    /* issue #63: snapshot the displayed screen's base alongside the
     * geometry it was read with (init_geom) -- same
     * captured-once-and-kept-consistent discipline as width/height. */
    c.fb_base    = amirfb_snapshot_base(c.width, c.height, c.native_bpp);
    rfb_pixfmt_r5g6b5(&c.pixfmt);
    /* issue #78: a dead connection's unflushed tail must never leak into
     * this session's stream. */
    g_send_buf_used = 0;
    if (rfb_session_start(&sess, &cfg, &ops, &c) < 0) {
        KPrintF((CONST_STRPTR)"amirfb: serve_connection: rfb_session_start failed, fd=%ld\n",
                (LONG)fd);
        return AMIRFB_CONN_AUTH_NONE;
    }
    /* issue #78: the greeting rfb_session_start just wrote is buffered --
     * it must reach the client before we block waiting for the client's
     * own reply (request/response deadlock otherwise). */
    if (amirfb_send_flush(&c) < 0)
        return AMIRFB_CONN_AUTH_NONE;

    /* Fresh connection: discard any dirty state accumulated before this
     * client connected (or left over from a previous one, since the
     * queue is global) -- first_update_pending forces a full baseline
     * frame regardless of what's drained here. Re-initialising rather
     * than draining (issue #29): dirty_queue_init was previously only
     * ever called once at server startup, which could race the card
     * hooks' very first mode-activation capture -- doing it
     * per-connection instead means every connection, even the first,
     * starts from a clean queue.
     *
     * issue #66: this used to ALSO synchronously re-prime the whole
     * tile-hash baseline here (tile_hash_scan() over the entire
     * framebuffer) before a single byte of this connection's own request
     * loop could run -- live-measured at 9.26 seconds for 800x600 under
     * Copperline, which is what actually made every new connection look
     * hung/refused. Unnecessary: first_update_pending (below) already
     * forces an unconditional full-frame resend that doesn't consult
     * g_tile_hashes at all, so nothing here needs the baseline to be
     * fresh before that first frame goes out. Resetting tile_scan_cursor
     * to 0 just means the periodic chunked scan in the loop below starts
     * its next sweep from the top -- the same eventual re-priming, just
     * spread across many small, non-blocking steps instead of one giant
     * one, and never gating this connection's own responsiveness on it. */
    dirty_queue_init(&g_dirty_queue);
    c.tile_scan_cursor = 0;

    for (;;) {
        fd_set readfds;
        ULONG sigmask = g_dirty_signal_num >= 0 ? (1UL << g_dirty_signal_num) : 0;
        LONG nready;
        struct timeval tv;

        FD_ZERO(&readfds);
        FD_SET(fd, &readfds);

        /* This bounds how promptly we react when NEITHER the socket nor
         * the dirty signal has anything for us. It is NOT what paces the
         * tile-hash scan below (issue #54/#66: the scan runs a small,
         * bounded chunk every single iteration unconditionally, not on a
         * timer) -- AMIRFB_TILE_HASH_INTERVAL_US just happens to also be
         * a reasonable idle-wakeup value for this unrelated purpose. */
        tv.tv_secs = 0;
        tv.tv_micro = AMIRFB_TILE_HASH_INTERVAL_US;

        /* issue #78: THE structural flush point -- every send path in
         * this file returns to this loop, so flushing here (before the
         * task blocks) guarantees nothing ever sits buffered while we
         * wait. Also where the vsync generation actually advances: only
         * once the batch that requested a bump has genuinely been handed
         * to the TCP stack (see g_amirfb_vsync_generation's comment). */
        if (amirfb_send_flush(&c) < 0)
            break;
        if (g_amirfb_vsync_bump_pending) {
            g_amirfb_vsync_bump_pending = 0;
            g_amirfb_vsync_generation++;
        }

        /* Blocks until the socket has data, our dirty signal fires, or the
         * timeout elapses -- the standard bsdsocket idiom for mixing
         * socket I/O with arbitrary Exec signals in one wait, so we react
         * to accelerated-op updates promptly without polling. */
        nready = WaitSelect(fd + 1, &readfds, NULL, NULL, &tv, &sigmask);
        if (nready < 0)
            break;

        if (FD_ISSET(fd, &readfds)) {
            n = recv(fd, (char *)buf, sizeof(buf), 0);
            if (n <= 0)
                break;
            if (rfb_session_input(&sess, buf, (size_t)n) < 0)
                break;
        }

        /* Checked every wake-up, independent of what caused it: a mode
         * switch is asynchronous to both client bytes and the dirty
         * signal. Must run before the timeout-driven tile-hash scan below
         * -- that scan always reads the live (possibly just-changed)
         * g_amirfb_active_geometry, so re-priming the hash baseline here
         * first is what stops it from comparing new-geometry tiles
         * against an old-geometry baseline (which would misreport
         * everywhere as changed). See amirfb_handle_mode_switch (issue #13). */
        if (amirfb_handle_mode_switch(&c, &sess) < 0)
            break;

        /* issue #62: the board just went active while this client is still
         * on the idle splash. If the newly-activated mode differs in
         * geometry, amirfb_handle_mode_switch above already announced the
         * resize and sent a real full frame (clearing showing_splash). If
         * it's the SAME geometry as the splash (the default 800x600), that
         * returned early, so drop the splash here: re-prime the tile-hash
         * baseline to the now-real content and clear the dirty queue (so
         * the client gets ONE clean full frame, not the splash followed by
         * a scatter of incremental dirty rects racing against it), then
         * resend. */
        if (c.showing_splash && g_amirfb_board_active) {
            dirty_queue_init(&g_dirty_queue);
            tile_hash_scan(c.fb_base, (size_t)c.width * c.native_bpp,
                          c.native_bpp, c.width, c.height, g_tile_hashes,
                          NULL, NULL);
            c.tile_scan_cursor = 0;  /* issue #66: baseline just got fully re-primed */
            amirfb_send_full_frame(&c);   /* board_active -> real content, clears flag */
        }

        /* Tile-hash scan for direct CPU writes under LockBitMap, which no
         * render-vector hook can observe at all (confirmed live: opening
         * a Workbench menu renders correctly into the shadow buffer but
         * produces zero hook records for it -- issue #10). Pushes
         * discovered changes straight into g_dirty_queue; no Signal()
         * needed since amirfb_try_send_update() runs right below in this
         * same iteration.
         *
         * issue #66: this used to be gated on real elapsed time (issue
         * #54: a fixed AMIRFB_TILE_HASH_INTERVAL_US between full sweeps,
         * checked every iteration regardless of what woke it, replacing
         * an even older "only if this iteration had nothing else to do"
         * gate that starved it under a continuously-polling client).
         * That whole approach assumed a full sweep was quick -- it isn't:
         * live-measured at 9.26 seconds for 800x600 under Copperline, a
         * single CPU-bound tile_hash_scan() call that long freezes this
         * connection's entire request/dirty-signal handling (and, since
         * this server only ever serves one client at a time, blocks any
         * new connection from being accepted too) for the whole sweep,
         * every single time the interval elapsed -- effectively
         * permanently, for the lifetime of any session. Fixed by
         * replacing the periodic FULL sweep with a small, bounded chunk
         * every iteration via tile_hash_scan_chunk() (see
         * AMIRFB_TILE_HASH_CHUNK_TILES below): total work per full sweep
         * is unchanged, but it's now spread across many WaitSelect
         * cycles instead of stalling one of them for the entire sweep,
         * so this connection (and the listener) stay responsive
         * throughout. c.tile_scan_cursor tracks progress and is reset to
         * 0 wherever geometry changes (connect, mode switch, splash
         * clear) since a stale cursor indexes the previous width's tile
         * grid.
         *
         * Uses c->width/c->height -- NOT a fresh g_amirfb_active_geometry
         * read -- deliberately, and this one took several rounds to find
         * (issue #28): even after the geometry read itself became a single
         * atomic load (no more torn width/height pairs), this call site
         * still independently re-read the *global* here, one full loop
         * iteration after amirfb_handle_mode_switch() above already took
         * its own independent snapshot of the same global earlier in this
         * same iteration. If the producer updates the geometry in the
         * narrow gap between those two reads, handle_mode_switch's
         * snapshot is the OLD size (so it sees no change, announces
         * nothing, c->width/height stay at the old size) while this scan's
         * later snapshot is the NEW size -- scanning and pushing dirty
         * tiles shaped for the new geometry one full iteration before the
         * client has been told about it. That is exactly the "rect exceeds
         * the last-announced desktop size" condition a real client reports
         * as a decode error, just one iteration ahead of the mode-switch
         * announcement instead of after it -- indistinguishable from the
         * bugs already fixed here without tracing the exact iteration it
         * happened on. Using c->width/c->height instead is safe by
         * construction: amirfb_handle_mode_switch() always runs first in
         * this same iteration and updates it to match any detected switch
         * before this line ever executes, so it can never be newer than
         * what has actually been announced. */
        {
            /* issue #75: adjacent changed tiles merge into spans before
             * being pushed -- see amirfb_tile_changed/amirfb_tile_span_
             * flush. Fresh accumulator per chunk call, flushed right
             * after, so a span never outlives the loop iteration that
             * built it. */
            struct amirfb_tile_span span = { 0, 0, 0, 0, 0 };
            tile_hash_scan_chunk(c.fb_base, (size_t)c.width * c.native_bpp,
                                 c.native_bpp, c.width, c.height, g_tile_hashes,
                                 &c.tile_scan_cursor, AMIRFB_TILE_HASH_CHUNK_TILES,
                                 amirfb_tile_changed, &span);
            amirfb_tile_span_flush(&span);
        }

        /* issue #30: cursor changes are pushed unsolicited (like the
         * resize announcements, #50), so this is checked every iteration
         * rather than only at full-frame time -- otherwise a pointer
         * shape change mid-connection (switching windows/apps) wouldn't
         * reach an already-connected client until its next full-frame
         * resend, which may be arbitrarily far in the future. Cheap when
         * nothing changed: one generation compare. */
        amirfb_maybe_send_cursor(&c);

        /* Checked on every wake-up regardless of which event fired: a
         * client request and new dirty data can each make the other
         * newly answerable. */
        amirfb_try_send_update(&c);
    }

    /* Every exit path above (WaitSelect error, recv failure/EOF, a
     * protocol error, an un-announceable mode switch) lands here -- release
     * anything this connection left held before the caller closes the
     * socket (issue #40). */
    /* issue #78: best-effort final flush so a buffered SecurityResult/
     * error message still reaches a client we're about to hang up on --
     * result deliberately ignored (the connection is ending either way). */
    (void)amirfb_send_flush(&c);
    amirfb_release_all_held();
    if (sess.auth_failed)
        return AMIRFB_CONN_AUTH_FAILED;
    if (sess.auth_ok)
        return AMIRFB_CONN_AUTH_OK;
    return AMIRFB_CONN_AUTH_NONE;
}

/* Rate-limits repeated VNC Authentication failures (issue #41,
 * docs/codebase-analysis.md observation 6): without a password
 * configured this never engages (serve_connection only ever returns
 * AMIRFB_CONN_AUTH_FAILED after an actual rejected attempt). A fixed
 * delay, not doubling -- simple, and the DES-56 ceiling this is
 * defending doesn't call for anything more elaborate; docs/proposal.md's
 * settled security posture (no encryption, tunnel for hostile networks)
 * already carries the real weight here, this is just a brake against
 * unlimited unattended guessing. */
#define AMIRFB_AUTH_FAIL_THRESHOLD    5
#define AMIRFB_AUTH_FAIL_DELAY_TICKS 150   /* 3 seconds at 50 ticks/sec */

void AmirfbServerTask(void)
{
    int lfd = -1;
    LONG retry_ticks = AMIRFB_BSDSOCKET_RETRY_MIN_TICKS;
    int one = 1;
    int consecutive_auth_failures = 0;
    struct sockaddr_in addr;

    /* issue #34 (observation 7): pin our own library open for as long as
     * this process exists, so LibExpunge can never free the code segment
     * this process is executing out from under it -- even if the caller
     * (rtg.library)'s own OpenLibrary reference were somehow dropped
     * early. "Dormant in practice" today (rtg.library never expunges a
     * running .card) per that observation's own framing -- this turns
     * "never expunge once the server is running" from a documented
     * convention nothing actually enforces into a real, code-level
     * guarantee. Never closed: this task's own loop below never
     * intentionally exits, so the reference is simply held for the
     * process's whole lifetime, same as a real board's memory is never
     * freed either (see FindCard's own comment on the arena). */
    OpenLibrary((STRPTR)LibName, 0);

    /* g_dirty_queue starts implicitly zeroed (static global, no explicit
     * init needed for the brief pre-first-connection window) --
     * serve_connection now calls dirty_queue_init() itself, once per
     * connection, with whatever mode is actually active at that point
     * (issue #29: this used to be a one-time call here, racing
     * AmirfbSetGC's first capture). */
    g_server_task = FindTask(NULL);
    g_dirty_signal_num = AllocSignal(-1);
    if (g_dirty_signal_num < 0)
        KPrintF((CONST_STRPTR)"amirfb: AmirfbServerTask: AllocSignal failed -- "
                "dirty updates only get noticed when the client's own next "
                "request happens to arrive, not promptly\n");

    /* Retry forever (issue #42) -- see AMIRFB_BSDSOCKET_RETRY_*_TICKS. */
    while (!SocketBase) {
        SocketBase = OpenLibrary((STRPTR)"bsdsocket.library", 4);
        if (SocketBase)
            break;
        KPrintF((CONST_STRPTR)"amirfb: AmirfbServerTask: bsdsocket.library not "
                "available yet, waiting %ld ticks (no TCP/IP stack up yet?)\n",
                (LONG)retry_ticks);
        Delay((ULONG)retry_ticks);
        if (retry_ticks < AMIRFB_BSDSOCKET_RETRY_MAX_TICKS) {
            retry_ticks *= 2;
            if (retry_ticks > AMIRFB_BSDSOCKET_RETRY_MAX_TICKS)
                retry_ticks = AMIRFB_BSDSOCKET_RETRY_MAX_TICKS;
        }
    }

    /* Non-fatal if this fails: pointer injection just won't do anything
     * (on_pointer no-ops without g_input_req), everything else still works. */
    amirfb_input_open();

    /* Non-fatal too: client pastes just no-op without it (issue #79). */
    amirfb_clipboard_open();

    /* Non-fatal if this fails: on_key's MapANSI() path treats a NULL
     * KeymapBase as "ungeneratable" and drops the character (fixed-table
     * non-printables don't need MapANSI at all, so those still work). */
    if (!KeymapBase)
        KeymapBase = OpenLibrary((STRPTR)"keymap.library", 37);
    if (!KeymapBase)
        KPrintF((CONST_STRPTR)"amirfb: AmirfbServerTask: keymap.library open failed\n");

    lfd = socket(AF_INET, SOCK_STREAM, 0);
    if (lfd < 0) {
        KPrintF((CONST_STRPTR)"amirfb: AmirfbServerTask: socket() failed\n");
        goto done;
    }

    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, (char *)&one, sizeof(one));

    memset(&addr, 0, sizeof(addr));
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port        = htons(g_amirfb_rfb_port);

    if (bind(lfd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        KPrintF((CONST_STRPTR)"amirfb: AmirfbServerTask: bind() port %ld failed\n",
                (LONG)g_amirfb_rfb_port);
        goto done;
    }
    /* Only one client is served at a time, but the backlog must be more
     * than 1: a client that reconnects before we've accept()ed its last
     * connection needs a second slot, and with a backlog of 1 some stacks
     * (macOS, via Copperline's host sockets) reset it instead of queueing. */
    if (listen(lfd, 5) < 0) {
        KPrintF((CONST_STRPTR)"amirfb: AmirfbServerTask: listen() failed\n");
        goto done;
    }

    KPrintF((CONST_STRPTR)"amirfb: AmirfbServerTask: listening on port %ld\n",
            (LONG)g_amirfb_rfb_port);

    for (;;) {
        int fd;
        int auth_result;

        /* Applied before accept(), not before answering the connection
         * that tripped the threshold -- penalises the NEXT attempt, so a
         * client that just failed doesn't get to immediately retry at
         * full speed, and a legitimate client connecting fresh (no
         * failures of its own yet) is never delayed by someone else's
         * guessing. */
        if (consecutive_auth_failures >= AMIRFB_AUTH_FAIL_THRESHOLD)
            Delay(AMIRFB_AUTH_FAIL_DELAY_TICKS);

        fd = accept(lfd, NULL, NULL);
        if (fd < 0)
            continue;
        /* RFB is a stream of small, latency-sensitive messages (pointer/key
         * events, tiny FramebufferUpdate rects) -- left at Nagle's default,
         * our own small writes wait to coalesce while the client's delayed
         * ACK waits on us, adding tens-to-hundreds of ms per round trip.
         * Disabling Nagle on the accepted socket (not the listening one --
         * TCP_NODELAY is a per-connection option) is the standard fix. */
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (char *)&one, sizeof(one));
        KPrintF((CONST_STRPTR)"amirfb: AmirfbServerTask: client connected, fd=%ld\n",
                (LONG)fd);
        auth_result = serve_connection(fd);
        if (auth_result == AMIRFB_CONN_AUTH_FAILED)
            consecutive_auth_failures++;
        else if (auth_result == AMIRFB_CONN_AUTH_OK)
            consecutive_auth_failures = 0;
        KPrintF((CONST_STRPTR)"amirfb: AmirfbServerTask: client disconnected, fd=%ld\n",
                (LONG)fd);
        CloseSocket(fd);
    }

done:
    if (lfd >= 0)
        CloseSocket(lfd);
    CloseLibrary(SocketBase);
}
