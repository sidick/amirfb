/*
 * amirfb_card.h -- fixed Phase 1 geometry shared between the card driver
 * and (later) the RFB server task.
 *
 * Phase 1 scope (docs/implementation-plan.md P1.2): one fixed mode, no
 * MAXMEM/MAXDEPTH budget logic yet (that's Phase 3, issue #12).
 */
#ifndef AMIRFB_CARD_H
#define AMIRFB_CARD_H

#define AMIRFB_FIXED_WIDTH       800
#define AMIRFB_FIXED_HEIGHT      600
#define AMIRFB_BYTESPERPIXEL     2                                   /* R5G6B5 */

/* Exact byte count of one screen's worth of pixels -- what the RFB server
 * sends per full-frame update. */
#define AMIRFB_FRAMEBUFFER_SIZE \
    ((ULONG)AMIRFB_FIXED_WIDTH * AMIRFB_FIXED_HEIGHT * AMIRFB_BYTESPERPIXEL)

/* Total VRAM declared to P96 (bi->MemorySize) -- deliberately larger than
 * one exact framebuffer. An arena sized with zero slack left P96's
 * bitmap allocator no room for its own bookkeeping, so it silently fell
 * back to allocating screen bitmaps from system RAM instead of our board
 * (p96GetBitMapAttr(P96BMA_ISONBOARD) read 0) -- see
 * docs/p1.4-workbench-on-board.md. 2MB matches the proposal's own
 * MAXMEM budget example for this exact resolution/depth. */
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
