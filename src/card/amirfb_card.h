/*
 * amirfb_card.h -- geometry shared between the card driver and the RFB
 * server task.
 *
 * Multiple resolutions (issue #29): the board now registers more than one
 * LibResolution/ModeInfo (see g_modes in amirfb_card.c), all at this one
 * fixed depth -- colour-depth changes (8-bit CLUT, issue #11) are a
 * separate, later increment, not this one. AMIRFB_DEFAULT_WIDTH/HEIGHT is
 * just the fallback g_amirfb_active_width/height start out at, before
 * AmirfbSetGC has ever captured which mode the core actually activated
 * (matches g_modes[0], today's original 800x600 mode) -- it does NOT mean
 * "the only mode" any more. MAXMEM/MAXDEPTH-driven mode *list* generation
 * is still Phase 3, issue #12.
 */
#ifndef AMIRFB_CARD_H
#define AMIRFB_CARD_H

#define AMIRFB_DEFAULT_WIDTH     800
#define AMIRFB_DEFAULT_HEIGHT    600
#define AMIRFB_BYTESPERPIXEL     2                                   /* R5G6B5 */

/* The largest width/height across g_modes (amirfb_card.c) -- must be kept
 * in sync with that table by hand (update both together), since these
 * need to be compile-time constants: InitCard's MaxHorResolution/
 * MaxVerResolution capability-ceiling fields and, more importantly, the
 * RFB server's static tile-hash array (g_tile_hashes in rfb_server.c)
 * both need a fixed upper bound, not something computed from a runtime
 * loop over the mode table. */
#define AMIRFB_MAX_WIDTH  1024
#define AMIRFB_MAX_HEIGHT 768

/* The currently-active mode's geometry, per AmirfbSetGC's capture (the
 * core's "activate this mode" call -- see its own comment in
 * amirfb_card.c). Read by both the card hooks (dirty-rect clamping) and
 * the RFB server task (ServerInit dimensions, shadow-buffer stride,
 * tile-hash geometry) -- same resident data segment, no IPC needed, same
 * pattern as g_amirfb_password below. Defined in amirfb_card.c. */
extern UWORD g_amirfb_active_width;
extern UWORD g_amirfb_active_height;

/* Total VRAM declared to P96 (bi->MemorySize) -- deliberately larger than
 * even the largest registered mode's exact framebuffer (1024x768x2 =
 * 1,572,864 bytes -- see g_modes in amirfb_card.c). An arena sized with
 * zero slack left P96's bitmap allocator no room for its own bookkeeping,
 * so it silently fell back to allocating screen bitmaps from system RAM
 * instead of our board (p96GetBitMapAttr(P96BMA_ISONBOARD) read 0) -- see
 * docs/p1.4-workbench-on-board.md. Budget-driven arena sizing (rather
 * than this fixed 2MB covering every mode we register) is Phase 3,
 * issue #12 -- not this pass. */
#define AMIRFB_ARENA_SIZE ((ULONG)2 * 1024 * 1024)

/* VNC Authentication password (issue #14), read from the monitor icon's
 * PASSWORD= tooltype by InitCard; empty means "not configured" (RFB
 * server offers no-auth None only, unchanged from before this existed).
 * A real config-file mechanism is planned (Phase 4 prefs work) -- this
 * is the interim, no-new-plumbing source since the driver already reads
 * ToolTypes here for board config. Defined in amirfb_card.c, read by the
 * RFB server task (same resident data segment, no IPC needed). 8 bytes
 * is VNC Authentication's own real limit (DES key length); a few extra
 * are just slack for a slightly-too-long tooltype value to truncate
 * into rather than overflow. */
#define AMIRFB_PASSWORD_MAXLEN 32
extern char g_amirfb_password[AMIRFB_PASSWORD_MAXLEN + 1];

#endif /* AMIRFB_CARD_H */
