/*
 * amirfb_card.c -- entry points for amirfb.card (Phase 1 skeleton).
 *
 * A P96 .card is a standard Exec library whose vector table is
 * Open/Close/Expunge/Null followed by FindCard (-30) and InitCard (-36);
 * see PiccoloSD64.card.asm in the P96 card SDK for the canonical layout.
 * The library wrapper (ROMTag + vector table) is Phase-1 work; this file
 * holds the two card-specific entry points it will dispatch to.
 *
 * Per the SDK: when P96 calls through the BoardInfo function table, a6 is
 * NOT a valid library base — all per-board state lives in bi->CardData.
 */
#include <exec/types.h>
#include <boardinfo.h>

/* Shadow-framebuffer arena defaults until MAXMEM/tooltype plumbing lands
 * (see docs/proposal.md "Memory budget"). 2MB yields 800x600x16. */
#define AMIRFB_DEFAULT_ARENA_SIZE (2UL * 1024 * 1024)

/*
 * FindCard: probe for the "hardware". A real driver searches expansion
 * space; we allocate the fast-RAM shadow arena and succeed if we got it.
 * Registers: a0 = BoardInfo, a6 = CardBase. Returns d0 = success.
 */
BOOL ASM FindCard(__REGA0(struct BoardInfo *bi))
{
    /* TODO(P1.2): AllocMem the arena (MEMF_FAST), set bi->MemoryBase,
     * bi->MemorySize, bi->BoardName. Fail cleanly if no fast RAM. */
    (void)bi;
    return FALSE;
}

/*
 * InitCard: fill in the BoardInfo — board type/flags, RGB formats,
 * mode limits, and the function-pointer table (SetSwitch, SetDacMode,
 * SetGC, SetPanning, SetSpritePosition, ..., and later the accelerated
 * ops that feed the dirty-region queue).
 * Registers: a0 = BoardInfo, a6 = CardBase. Returns d0 = success.
 */
BOOL ASM InitCard(__REGA0(struct BoardInfo *bi))
{
    /* TODO(P1.2): populate bi per docs/reference-boardinfo-abi.md.
     * Start with RGBFF_R5G6B5 only, one clock, no hardware sprite
     * (Cursor pseudo-encoding replaces it on the wire). */
    (void)bi;
    return FALSE;
}
