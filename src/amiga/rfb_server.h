/*
 * rfb_server.h -- RFB server process for amirfb.card.
 *
 * Spawned via CreateNewProcTagList from InitCard (docs/proposal.md
 * "Execution model": card hooks never touch the network; all
 * bsdsocket/encoding work lives in this process).
 */
#ifndef AMIRFB_RFB_SERVER_H
#define AMIRFB_RFB_SERVER_H

#include <exec/types.h>

#include "../rfb/dirty_queue.h"

/* Process entry point (CreateNewProcTagList NP_Entry). Reads the shadow
 * framebuffer base from AmirfbServerSetFramebuffer() -- classic AmigaOS
 * has no NP_UserData tag, so a library-global is the standard way to
 * hand one piece of startup data to a freshly spawned process sharing
 * the same resident code/data segment. Single-board assumption: fine
 * for Phase 1 (this driver supports exactly one board instance). */
void AmirfbServerTask(void);

/* Call from InitCard before CreateNewProcTagList(NP_Entry=AmirfbServerTask).
 * issue #63: takes the whole ARENA (bi->MemoryBase/MemorySize) -- the base
 * doubles as the pre-first-activation default framebuffer and, with size,
 * as the bounds the SetPanning-tracked g_amirfb_active_fb is clamped
 * against before the server reads through it. */
void AmirfbServerSetFramebuffer(UBYTE *framebuffer, ULONG size);

/* Card render hooks (P2, issue #6) call this after performing an
 * accelerated op via its *Default renderer, to record what changed for
 * RFB encoding synthesis. Never blocks (dirty_queue_push() never does),
 * safe from the rendering task's context including interrupt time --
 * see docs/proposal.md "Execution model" and src/rfb/dirty_queue.h. */
void AmirfbServerPushDirty(const dirty_rec *rec);

/* issue #30: the real Amiga pointer's current shape, polled from
 * bi->MouseWidth/Height/XOffset/YOffset/MouseImageBuffer/MouseChunky by
 * amirfb_poll_cursor() (amirfb_card.c) -- there is no per-change
 * callback for a soft-sprite board (SetSprite/SetSpriteImage/
 * SetSpriteColor confirmed live to never fire), so this is polled
 * opportunistically from the same render-hook call sites that already
 * capture active geometry, not pushed on a real event. Sent to the
 * client via RFB's Cursor pseudo-encoding (client-side render, per the
 * user's own stated preference over compositing on the Amiga side) --
 * replaces the #15 placeholder entirely, not layered on top of it (the
 * real cursor already renders correctly into board memory via the
 * core's own EnableSoftSprite/Default, so a synthetic overlay on top of
 * that would just be a second, wrong-shaped cursor).
 *
 * MAXSPRITEWIDTH/MAXSPRITEHEIGHT (boardinfo.h) are 32/48 -- real,
 * documented upper bounds on any sprite image, not a guess. */
#define AMIRFB_CURSOR_MAX_WIDTH  32
#define AMIRFB_CURSOR_MAX_HEIGHT 48
#define AMIRFB_CURSOR_MASK_ROW_BYTES ((AMIRFB_CURSOR_MAX_WIDTH + 7) / 8)
#define AMIRFB_CURSOR_MASK_BYTES (AMIRFB_CURSOR_MASK_ROW_BYTES * AMIRFB_CURSOR_MAX_HEIGHT)
#define AMIRFB_CURSOR_MAX_PIXELS (AMIRFB_CURSOR_MAX_WIDTH * AMIRFB_CURSOR_MAX_HEIGHT)

/* width==0 means "nothing captured yet" (e.g. very early boot, before
 * any render hook has fired) -- the server sends no cursor at all
 * rather than a placeholder in that window. `mask` is already in RFB
 * Cursor pseudo-encoding wire form (one bit/pixel, MSB-first, each row
 * padded to a byte -- see rfb_encode_cursor's own doc comment); `pixels`
 * is native R5G6B5 (AMIRFB_BYTESPERPIXEL), row-major, w*h entries --
 * converted to each connection's own negotiated pixel format at send
 * time, not here (this is shared, connection-independent state).
 * Copies under Disable()/Enable(): called from card hooks, which run
 * "sometimes at interrupt time" (see docs/proposal.md), same rationale
 * as AmirfbServerPushDirty's own critical section (issue #53). */
void AmirfbServerUpdateCursor(UWORD width, UWORD height,
                              WORD hotspot_x, WORD hotspot_y,
                              const UBYTE *mask, const UWORD *pixels);

/* issue #33: bumped once per real FramebufferUpdate the server task ships
 * to the connected client (amirfb_try_send_update, rfb_server.c) --
 * AmirfbWaitVerticalSync (amirfb_card.c) polls this to pace
 * double-buffering applications to our real update cadence instead of a
 * fictional fixed refresh rate, per the BoardInfo spec's own
 * "best-effort, no real vblank" wording for a board with no CRTC. Flows
 * the opposite direction from every other cross-task global here (server
 * task is the sole writer; an arbitrary caller task on the WaitVerticalSync
 * side is the reader) -- see its own definition in rfb_server.c for why
 * that needs no Disable()/Enable(). */
extern ULONG g_amirfb_vsync_generation;

/* issue #11: the current CLUT-mode palette, pushed from AmirfbSetColorArray
 * (amirfb_card.c) -- `rgb` is `count` R,G,B UBYTE triples (3*count bytes),
 * copied from bi->CLUT[start..start+count) as-is (already plain 0-255 per
 * channel, per boardinfo.h's struct CLUTEntry -- no bit-depth shifting
 * needed, unlike a real hardware DAC). Plain UBYTE triples rather than
 * struct CLUTEntry itself so this header doesn't need to pull in the P96
 * SDK headers just for this one declaration.
 *
 * Copies under Disable()/Enable(), same rationale as AmirfbServerUpdateCursor
 * above: SetColorArray is a card hook, callable from the rendering task's
 * context including interrupt time. Unlike the cursor (which is POLLED
 * opportunistically, no per-change callback), this fires on a genuine P96
 * core event, so every call here really is a real change -- no memcmp
 * gating needed on the producer side. */
#define AMIRFB_CLUT_ENTRIES 256

void AmirfbServerUpdateClut(UWORD start, UWORD count, const UBYTE *rgb);

#endif /* AMIRFB_RFB_SERVER_H */
