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
#define AMIRFB_ARENA_SIZE \
    ((ULONG)AMIRFB_FIXED_WIDTH * AMIRFB_FIXED_HEIGHT * AMIRFB_BYTESPERPIXEL)

#endif /* AMIRFB_CARD_H */
