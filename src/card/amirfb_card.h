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

#endif /* AMIRFB_CARD_H */
