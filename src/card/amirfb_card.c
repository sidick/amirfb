/*
 * amirfb_card.c -- amirfb.card: the Picasso96 virtual board driver.
 *
 * A standard Exec AUTOINIT library, loaded by rtg.library from
 * LIBS:Picasso96/amirfb.card when a monitor icon carries BOARDTYPE=amirfb
 * (docs/implementation-plan.md P1.2/P1.3 -- we ship no monitor binary of
 * our own; see issue #2/#3). Library boilerplate (ROMTag/AUTOINIT/
 * Open-Close-Expunge) follows the same pattern already proven in
 * ~/src/p96-experiment/src/rtg/rtg_library.c for this exact toolchain.
 *
 * Vector-call convention throughout (docs/reference-boardinfo-abi.md
 * SS4/SS1): every BoardInfo vector takes a0 = struct BoardInfo *; a6 is
 * NEVER a valid library base in that context (per-instance state lives in
 * BoardInfo, e.g. CardData[16], not in library globals). FindCard/InitCard
 * are ordinary library calls, so THEY do receive a6 = our CardBase.
 *
 * Phase 1 scope (P1.2): FindCard reserves a fixed-size fast-RAM arena;
 * InitCard advertises exactly one mode (800x600 R5G6B5) and implements
 * every vector the ABI marks as "driver responsibility, no *Default" --
 * real logic where it affects correctness (CalculateBytesPerRow,
 * ResolvePixelClock/GetPixelClock), safe no-ops elsewhere, documented per
 * vector. No render vectors are touched: they stay pointed at the core's
 * *Default CPU renderers (docs/reference-boardinfo-abi.md SS5), so this
 * driver draws correctly with zero acceleration -- exactly the minimal-
 * driver contract the ABI describes.
 *
 * VERIFIED live under free Picasso96 (rtg.library 40.3945, dev VM,
 * 2026-07-25): FindCard/InitCard both succeed; P96CheckBoards reports
 * "Board 0: amirfb.card", 960000 bytes (== 800*600*2, exactly our arena),
 * RGBFormats R5G6B5 -- our capability fields round-trip through the real
 * engine correctly.
 *
 * RESOLVED (issue #2, docs/p1.2-mode-registration-findings.md): earlier
 * ModeList showed zero modes because we never populated
 * bi->ResolutionsList. Per settings.h's own comment ("only used within
 * rtg.library") and confirmed against Amiberry's own working uaegfx
 * driver (src/osdep/picasso96.cpp addmode()/FillBoardInfo()): a card
 * driver is expected to build its own struct LibResolution + struct
 * ModeInfo and AddTail() them onto bi->ResolutionsList during InitCard --
 * this is NOT automatic, has nothing to do with DEVS:Picasso96Settings
 * (that's a separate, optional user-configuration layer), and the core
 * does its own display-database injection FROM whatever is in this list.
 * Ruled out before finding this: BoardType registration status
 * (BT_uaegfx vs BT_Prototype7, isolated and combined with a settings
 * file) -- three independent negative results, see the findings doc.
 *
 * VERIFIED FIXED live (2026-07-25): with AmirfbRegisterResolution() added,
 * ModeList reports "amirfb.card: 800x600 16 bit HiColor RGB"; the mode's
 * ModeNotAvailable() is 0 (available, versus 8192 on the old
 * auto-placeholder); and a screen opens successfully at 800x600 via both
 * plain Intuition OpenScreenTagList and p96OpenScreenTags.
 *
 * RESOLVED (2026-07-25): a screen opened fine but its bitmap wasn't
 * actually on our board (p96GetBitMapAttr(P96BMA_ISONBOARD) read 0,
 * pixel address outside our arena entirely) -- P96's bitmap allocator
 * had zero slack in a MemorySize sized to exactly one framebuffer and
 * silently fell back to system RAM. AMIRFB_ARENA_SIZE is now a real 2MB
 * (matching the proposal's own MAXMEM example for this resolution/depth),
 * decoupled from AMIRFB_FRAMEBUFFER_SIZE (the exact bytes the RFB server
 * sends). Verified live end-to-end: real graphics (p96RectFill colour
 * bands) drawn into a screen on our board's actual VRAM, read back
 * byte-exact over a live RFB connection -- ISONBOARD=1, BOARDMEMBASE ==
 * bi->MemoryBase exactly (the single bitmap lands at arena offset 0, no
 * further offset math needed for Phase 1's one-screen assumption).
 *
 * Phase 1's "a VNC client shows real rendered content" goal is now fully
 * demonstrated end-to-end. Remaining Phase 1 work is P1.4 (formalize the
 * amiberry test harness), not anything in this file.
 */

#include <exec/types.h>
#include <exec/resident.h>
#include <exec/libraries.h>
#include <exec/execbase.h>
#include <exec/memory.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <dos/dostags.h>
#include <clib/debug_protos.h>

#include <string.h>

#include <boardinfo.h>

#include "amirfb_card.h"
#include "../amiga/rfb_server.h"
#include "version.h"

/* SysBase/DOSBase: consumed by the <proto/exec.h>/<proto/dos.h> inline
 * call macros. Those headers only extern-declare the globals (expecting
 * ixemul/libnix's normal startup code to define and set them); since we
 * build with -nostdlib and no such runtime, WE must provide the actual
 * definitions. SysBase is set in LibInit (see rtg_library.c for the
 * identical pattern); DOSBase is opened once below in InitCard (needed
 * there for CreateNewProcTags; the spawned server process's Delay()
 * reuses it, since it shares this same resident data segment -- not a
 * re-open). */
struct ExecBase  *SysBase;
struct DosLibrary *DOSBase;

char g_amirfb_password[AMIRFB_PASSWORD_MAXLEN + 1];

/* ---- identity ---------------------------------------------------------- */

static const char LibName[]     = "amirfb.card";
static const char LibIdString[] = AMIRFB_VERSTRING "\r\n";

#define LIBVERSION  0
#define LIBREVISION 1

/* ---- Resolution registration --------------------------------------------
 * A card driver populates bi->ResolutionsList itself (settings.h documents
 * struct LibResolution as "only used within rtg.library"); the core does
 * NOT synthesise resolutions from capability fields alone -- see the
 * verification note atop this file. Confirmed against Amiberry's own
 * working uaegfx driver (src/osdep/picasso96.cpp addmode()/FillBoardInfo()),
 * whose exact working values we reuse below for the timing placeholders
 * (we have no real CRTC, so these are deliberately not invented VESA-style
 * numbers): HorTotal/VerTotal = dimension+8, trivial 2-pixel sync/8-pixel
 * blank, Clock/ClockDivide=98/14, PixelClock = width*height*60.
 *
 * DisplayID is entirely ours to choose (unlike the old auto-placeholder,
 * where the core picked one itself) -- 0x6000_1000 is just an unclaimed
 * block distinct from native (0x0000), this VM's Altais board (0x0002),
 * and Amiberry's own uaegfx scheme (0x5000+).
 */
#define AMIRFB_DISPLAY_ID 0x60001000UL

static BOOL AmirfbRegisterResolution(struct BoardInfo *bi)
{
    struct LibResolution *res;
    struct ModeInfo *mi;
    static const char name[] = "amirfb:800x600";
    int i;

    res = (struct LibResolution *)AllocMem(sizeof(struct LibResolution),
                                           MEMF_PUBLIC | MEMF_CLEAR);
    mi  = (struct ModeInfo *)AllocMem(sizeof(struct ModeInfo),
                                      MEMF_PUBLIC | MEMF_CLEAR);
    if (!res || !mi) {
        if (res) FreeMem(res, sizeof(struct LibResolution));
        if (mi)  FreeMem(mi, sizeof(struct ModeInfo));
        KPrintF((CONST_STRPTR)"amirfb: AmirfbRegisterResolution: AllocMem failed\n");
        return FALSE;
    }

    mi->Active       = 1;
    mi->Width        = AMIRFB_FIXED_WIDTH;
    mi->Height       = AMIRFB_FIXED_HEIGHT;
    mi->Depth        = 16;
    mi->Flags        = 0;
    mi->HorTotal     = AMIRFB_FIXED_WIDTH + 8;
    mi->HorBlankSize = 8;
    mi->HorSyncStart = 2;
    mi->HorSyncSize  = 2;
    mi->VerTotal     = AMIRFB_FIXED_HEIGHT + 8;
    mi->VerBlankSize = 8;
    mi->VerSyncStart = 2;
    mi->VerSyncSize  = 2;
    mi->pll1.Clock       = 98;
    mi->pll2.ClockDivide = 14;
    mi->PixelClock   = (ULONG)AMIRFB_FIXED_WIDTH * AMIRFB_FIXED_HEIGHT * 60;

    res->P96ID[0] = 'A'; res->P96ID[1] = 'R'; res->P96ID[2] = 'F';
    res->P96ID[3] = 'B'; res->P96ID[4] = '-'; res->P96ID[5] = '0';
    for (i = 0; name[i] && i < MAXRESOLUTIONNAMELENGTH - 1; i++)
        res->Name[i] = name[i];
    res->Name[i] = '\0';

    res->DisplayID      = AMIRFB_DISPLAY_ID;
    res->Width          = AMIRFB_FIXED_WIDTH;
    res->Height         = AMIRFB_FIXED_HEIGHT;
    res->Flags          = P96F_PUBLIC;
    res->Modes[HICOLOR] = mi;
    res->BoardInfo      = bi;

    AddTail((struct List *)&bi->ResolutionsList, (struct Node *)res);
    return TRUE;
}

/* ---- FindCard / InitCard ------------------------------------------------
 * Standard AmigaOS library calls: a6 = struct CardBase * (our library
 * base). Unlike the BoardInfo vectors below, these DO get a valid a6.
 */

static BOOL FindCard(struct BoardInfo *bi __asm("a0"),
                     struct CardBase *base __asm("a6"))
{
    APTR arena;

    (void)base;

    /* We ARE the "hardware": no expansion-bus probe (contrast
     * PiccoloSD64.card.asm's FindConfigDev loop, which is real-Zorro-only).
     * Reserve the shadow framebuffer arena from fast RAM, per the minimum
     * system requirement in docs/proposal.md ("4MB fast minimum"). Failing
     * that requirement cleanly (FindCard returns FALSE) is correct: a
     * machine without it does not meet our floor. */
    arena = AllocMem(AMIRFB_ARENA_SIZE, MEMF_FAST | MEMF_CLEAR);
    if (!arena) {
        KPrintF((CONST_STRPTR)"amirfb: FindCard: AllocMem(%ld) failed\n",
                (LONG)AMIRFB_ARENA_SIZE);
        return FALSE;
    }

    bi->MemoryBase   = (UBYTE *)arena;
    bi->MemoryIOBase = (UBYTE *)arena;  /* no secondary/banked aperture */
    bi->MemorySize   = AMIRFB_ARENA_SIZE;
    bi->RegisterBase = NULL;            /* no MMIO -- pure software board */

    return TRUE;
}

/* ---- vectors InitCard installs (no *Default exists for any of these) --- */

/* No physical monitor cable to switch between Amiga and RTG output. */
static BOOL AmirfbSetSwitch(struct BoardInfo *bi __asm("a0"),
                            BOOL enable __asm("d0"))
{
    (void)bi; (void)enable;
    return TRUE;
}

/* R5G6B5 has no palette; nothing to load. */
static void AmirfbSetColorArray(struct BoardInfo *bi __asm("a0"),
                                UWORD start __asm("d0"),
                                UWORD count __asm("d1"))
{
    (void)bi; (void)start; (void)count;
}

/* No real RAMDAC to reconfigure. */
static void AmirfbSetDAC(struct BoardInfo *bi __asm("a0"),
                         UWORD unused __asm("d0"),
                         RGBFTYPE format __asm("d7"))
{
    (void)bi; (void)unused; (void)format;
}

/* No CRTC: we offer exactly one mode, so there is nothing to program. */
static void AmirfbSetGC(struct BoardInfo *bi __asm("a0"),
                        struct ModeInfo *mi __asm("a1"),
                        BOOL border __asm("d0"))
{
    (void)bi; (void)mi; (void)border;
}

/* No scan-out register to reposition (single fixed-origin framebuffer;
 * scrolling/panning is not part of Phase 1).
 *
 * Parameter order below mirrors include/p96sdk/boardinfo.h positionally
 * (d0, d3, d1, d2, d7) -- register tags make the *calling* convention
 * order-independent, but plain-C function-pointer-type compatibility is
 * positional, so this must match the header's declaration order exactly
 * or the bi->SetPanning assignment below silently mistypes the pointer. */
static void AmirfbSetPanning(struct BoardInfo *bi __asm("a0"),
                             UBYTE *memory __asm("a1"),
                             UWORD width __asm("d0"),
                             UWORD bpr __asm("d3"),
                             WORD xoffset __asm("d1"),
                             WORD yoffset __asm("d2"),
                             RGBFTYPE format __asm("d7"))
{
    (void)bi; (void)memory; (void)width; (void)bpr; (void)xoffset;
    (void)yoffset; (void)format;
}

/* Correctness-critical: the actual scan-out/render stride for a width in
 * our one format. Real logic, not a stub -- get this wrong and rendering
 * geometry breaks (docs/reference-rtg-gotchas.md #4). */
static UWORD AmirfbCalculateBytesPerRow(struct BoardInfo *bi __asm("a0"),
                                        UWORD width __asm("d0"),
                                        UWORD unused __asm("d1"),
                                        struct ModeInfo *mi __asm("a1"),
                                        RGBFTYPE format __asm("d7"))
{
    (void)bi; (void)unused; (void)mi; (void)format;
    return (UWORD)(width * AMIRFB_BYTESPERPIXEL);
}

/* No alignment requirement (BIF_NEEDSALIGNMENT is not set) -- identity. */
static APTR AmirfbCalculateMemory(struct BoardInfo *bi __asm("a0"),
                                  APTR memory __asm("a1"),
                                  struct RenderInfo *ri __asm("d0"),
                                  RGBFTYPE format __asm("d7"))
{
    (void)bi; (void)ri; (void)format;
    return memory;
}

/* Single-format board: nothing else to coexist with, so our one format is
 * always "compatible with itself". */
static ULONG AmirfbGetCompatibleFormats(struct BoardInfo *bi __asm("a0"),
                                        RGBFTYPE format __asm("d7"))
{
    (void)format;
    return bi->RGBFormats;
}

/* No physical display to blank/unblank. */
static BOOL AmirfbSetDisplay(struct BoardInfo *bi __asm("a0"),
                            BOOL enable __asm("d0"))
{
    (void)bi; (void)enable;
    return TRUE;
}

/* One nominal pixel clock for the one mode we offer; no real PLL to
 * search, so always resolve to it. */
#define AMIRFB_NOMINAL_PIXELCLOCK 36000000UL  /* ~800x600@60 class */

static LONG AmirfbResolvePixelClock(struct BoardInfo *bi __asm("a0"),
                                    struct ModeInfo *mi __asm("a1"),
                                    ULONG clock __asm("d0"),
                                    RGBFTYPE format __asm("d7"))
{
    (void)bi; (void)clock; (void)format;
    if (mi) {
        mi->pll1.Clock       = 0;
        mi->pll2.ClockDivide = 0;
        mi->PixelClock       = AMIRFB_NOMINAL_PIXELCLOCK;
    }
    return 0;
}

static ULONG AmirfbGetPixelClock(struct BoardInfo *bi __asm("a0"),
                                 struct ModeInfo *mi __asm("a1"),
                                 ULONG index __asm("d0"),
                                 RGBFTYPE format __asm("d7"))
{
    (void)bi; (void)mi; (void)format;
    return (index == 0) ? AMIRFB_NOMINAL_PIXELCLOCK : 0;
}

/* No real PLL to load -- ResolvePixelClock already recorded the (fixed)
 * nominal clock in the ModeInfo. */
static void AmirfbSetClock(struct BoardInfo *bi __asm("a0"))
{
    (void)bi;
}

/* Single memory access mode: chunky VRAM, no bank switching. */
static void AmirfbSetMemoryMode(struct BoardInfo *bi __asm("a0"),
                                RGBFTYPE format __asm("d7"))
{
    (void)bi; (void)format;
}

/* Planar write/clear/read-plane controls are meaningless: we never
 * advertise RGBFB_NONE (planar). */
static void AmirfbSetWriteMask(struct BoardInfo *bi __asm("a0"),
                               UBYTE mask __asm("d0"))
{
    (void)bi; (void)mask;
}

static void AmirfbSetClearMask(struct BoardInfo *bi __asm("a0"),
                               UBYTE mask __asm("d0"))
{
    (void)bi; (void)mask;
}

static void AmirfbSetReadPlane(struct BoardInfo *bi __asm("a0"),
                               UBYTE plane __asm("d0"))
{
    (void)bi; (void)plane;
}

/* No real vblank to wait for (BIF_VBLANKINTERRUPT is not set) -- return
 * immediately rather than hang a caller expecting a wait. */
static void AmirfbWaitVerticalSync(struct BoardInfo *bi __asm("a0"),
                                   BOOL wait __asm("d0"))
{
    (void)bi; (void)wait;
}

/* We do not provide a board interrupt. */
static BOOL AmirfbSetInterrupt(struct BoardInfo *bi __asm("a0"),
                              BOOL enable __asm("d0"))
{
    (void)bi; (void)enable;
    return FALSE;
}

/* No accelerator, so nothing is ever busy. */
static void AmirfbWaitBlitter(struct BoardInfo *bi __asm("a0"))
{
    (void)bi;
}

static BOOL AmirfbGetVSyncState(struct BoardInfo *bi __asm("a0"),
                               BOOL unused __asm("d0"))
{
    (void)bi; (void)unused;
    return FALSE;
}

static ULONG AmirfbGetVBeamPos(struct BoardInfo *bi __asm("a0"))
{
    (void)bi;
    return 0;
}

/* No real monitor power states to enter. */
static void AmirfbSetDPMSLevel(struct BoardInfo *bi __asm("a0"),
                               ULONG level __asm("d0"))
{
    (void)bi; (void)level;
}

/* No hardware mouse sprite (SoftSpriteFlags covers our one format, so the
 * core should route the pointer through EnableSoftSprite instead -- these
 * stay real, harmless stubs rather than NULL in case they are ever called
 * anyway; see docs/reference-boardinfo-abi.md SS7 on never leaving a
 * driver-owned vector unset). */
static BOOL AmirfbSetSprite(struct BoardInfo *bi __asm("a0"),
                           BOOL enable __asm("d0"),
                           RGBFTYPE format __asm("d7"))
{
    (void)bi; (void)enable; (void)format;
    return FALSE;
}

static void AmirfbSetSpritePosition(struct BoardInfo *bi __asm("a0"),
                                   WORD x __asm("d0"),
                                   WORD y __asm("d1"),
                                   RGBFTYPE format __asm("d7"))
{
    (void)bi; (void)x; (void)y; (void)format;
}

static void AmirfbSetSpriteImage(struct BoardInfo *bi __asm("a0"),
                                 RGBFTYPE format __asm("d7"))
{
    (void)bi; (void)format;
}

static void AmirfbSetSpriteColor(struct BoardInfo *bi __asm("a0"),
                                 UBYTE index __asm("d0"),
                                 UBYTE red __asm("d1"),
                                 UBYTE green __asm("d2"),
                                 UBYTE blue __asm("d3"),
                                 RGBFTYPE format __asm("d7"))
{
    (void)bi; (void)index; (void)red; (void)green; (void)blue; (void)format;
}

/* Three more driver-owned vectors with no *Default counterpart (verified
 * against boardinfo.h), unrelated to any feature we implement in Phase 1
 * but still real crash risks if left NULL and called anyway -- same
 * never-leave-a-required-vector-unset principle as the sprite stubs
 * above (per the p96-driver-development skill / reference-boardinfo-abi.md). */

/* Screen dragging (split-scroll) is not a Phase 1 feature; no split
 * position to program. */
static void AmirfbSetSplitPosition(struct BoardInfo *bi __asm("a0"),
                                   SHORT ypos __asm("d0"))
{
    (void)bi; (void)ypos;
}

/* Only meaningful for boards that switch VRAM access mode per format;
 * Phase 1 has exactly one format and one allocation pool to reinit. */
static void AmirfbReInitMemory(struct BoardInfo *bi __asm("a0"),
                               RGBFTYPE format __asm("d7"))
{
    (void)bi; (void)format;
}

/* Fixed-address allocation is only needed for screen dragging (which we
 * don't support); report failure rather than silently pretending to
 * honour a target address we can't allocate at. */
static APTR AmirfbAllocCardMemAbs(struct BoardInfo *bi __asm("a0"),
                                  ULONG size __asm("d0"),
                                  char *target __asm("a1"))
{
    (void)bi; (void)size; (void)target;
    return NULL;
}

/* ---- accelerated-op dirty tracking (P2, issue #6) -------------------------
 *
 * FillRect/BlitRect still perform the actual operation via their *Default
 * CPU renderer -- we have no real acceleration hardware, so "synthesis"
 * here means recording enough about the op for the RFB server to encode
 * it directly (RRE for a solid fill, CopyRect for a same-surface blit)
 * without ever reading pixels back out of the shadow buffer, per
 * docs/proposal.md ("several RFB encodings can be synthesised directly
 * from P96 operations without ever reading the framebuffer").
 *
 * Only pushes a dirty record when the op's RenderInfo->Memory is our one
 * visible framebuffer (bi->MemoryBase) -- Phase 1/2's single-screen
 * assumption. An op against some other (off-screen) bitmap on our board
 * still gets drawn correctly via *Default, just isn't reported as a
 * screen change: the safe direction to be wrong in is silently missing
 * an update to a buffer nobody's looking at, not corrupting the RFB
 * stream with content from it. */
static void AmirfbFillRect(struct BoardInfo *bi __asm("a0"),
                          struct RenderInfo *ri __asm("a1"),
                          WORD x __asm("d0"), WORD y __asm("d1"),
                          WORD w __asm("d2"), WORD h __asm("d3"),
                          ULONG color __asm("d4"), UBYTE mask __asm("d5"),
                          RGBFTYPE format __asm("d7"))
{
    bi->FillRectDefault(bi, ri, x, y, w, h, color, mask, format);

    if (ri->Memory == (APTR)bi->MemoryBase) {
        dirty_rec rec;
        memset(&rec, 0, sizeof(rec));
        rec.op    = DIRTY_OP_FILLRECT;
        rec.x     = (uint16_t)x;
        rec.y     = (uint16_t)y;
        rec.w     = (uint16_t)w;
        rec.h     = (uint16_t)h;
        rec.color = (uint32_t)color;
        AmirfbServerPushDirty(&rec);
    }
}

/* Register args per boardinfo.h and confirmed against ~/src/p96-experiment's
 * own reference driver docs (d0,d1=srcx,srcy; d2,d3=dstx,dsty; d4,d5=w,h;
 * d6=mask) -- BlitRect operates on a single RenderInfo (source and dest
 * within the same surface), exactly RFB CopyRect's own "copy from
 * elsewhere in the same framebuffer" shape. */
static void AmirfbBlitRect(struct BoardInfo *bi __asm("a0"),
                          struct RenderInfo *ri __asm("a1"),
                          WORD srcx __asm("d0"), WORD srcy __asm("d1"),
                          WORD dstx __asm("d2"), WORD dsty __asm("d3"),
                          WORD w __asm("d4"), WORD h __asm("d5"),
                          UBYTE mask __asm("d6"), RGBFTYPE format __asm("d7"))
{
    bi->BlitRectDefault(bi, ri, srcx, srcy, dstx, dsty, w, h, mask, format);

    if (ri->Memory == (APTR)bi->MemoryBase) {
        dirty_rec rec;
        memset(&rec, 0, sizeof(rec));
        rec.op    = DIRTY_OP_COPYRECT;
        rec.x     = (uint16_t)dstx;
        rec.y     = (uint16_t)dsty;
        rec.w     = (uint16_t)w;
        rec.h     = (uint16_t)h;
        rec.src_x = (uint16_t)srcx;
        rec.src_y = (uint16_t)srcy;
        AmirfbServerPushDirty(&rec);
    }
}

/* Shared by the render vectors below that have no compact synthesis
 * target (InvertRect/BlitTemplate/BlitPattern carry an exact rect but no
 * single colour/source to encode from; DrawLine doesn't even carry a
 * rect, see AmirfbDrawLine) -- pushes a plain DIRTY_OP_GENERIC record, so
 * the RFB server knows to re-encode that area from the shadow buffer
 * rather than leaving it stale. Clamps to the visible screen: unlike
 * FillRect/BlitRect (whose coordinates come straight from P96 core,
 * already clipped to the bitmap), DrawLine's bounding box here is our
 * own approximation and could stray outside it. */
static void amirfb_push_generic_dirty(struct BoardInfo *bi, struct RenderInfo *ri,
                                      WORD x, WORD y, WORD w, WORD h)
{
    dirty_rec rec;

    if (ri->Memory != (APTR)bi->MemoryBase)
        return;

    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (w <= 0 || h <= 0 || x >= AMIRFB_FIXED_WIDTH || y >= AMIRFB_FIXED_HEIGHT)
        return;
    if (x + w > AMIRFB_FIXED_WIDTH)  w = AMIRFB_FIXED_WIDTH - x;
    if (y + h > AMIRFB_FIXED_HEIGHT) h = AMIRFB_FIXED_HEIGHT - y;

    memset(&rec, 0, sizeof(rec));
    rec.op = DIRTY_OP_GENERIC;
    rec.x = (uint16_t)x;
    rec.y = (uint16_t)y;
    rec.w = (uint16_t)w;
    rec.h = (uint16_t)h;
    AmirfbServerPushDirty(&rec);
}

/* Used for the icon-selection highlight (proven live in issue #7's
 * pointer-injection test: clicking an icon inverts it) among other
 * things -- without this hook, that kind of change would go completely
 * unreported to the dirty queue and never reach a connected client. */
static void AmirfbInvertRect(struct BoardInfo *bi __asm("a0"),
                            struct RenderInfo *ri __asm("a1"),
                            WORD x __asm("d0"), WORD y __asm("d1"),
                            WORD w __asm("d2"), WORD h __asm("d3"),
                            UBYTE mask __asm("d4"), RGBFTYPE format __asm("d7"))
{
    bi->InvertRectDefault(bi, ri, x, y, w, h, mask, format);
    amirfb_push_generic_dirty(bi, ri, x, y, w, h);
}

/* Font/text glyph rendering goes through this -- easily the single most
 * common render op in normal Workbench/window use after FillRect, so
 * leaving it unhooked would make most on-screen text invisible over RFB
 * under the new dirty-queue-driven model. */
static void AmirfbBlitTemplate(struct BoardInfo *bi __asm("a0"),
                              struct RenderInfo *ri __asm("a1"),
                              struct Template *tmpl __asm("a2"),
                              WORD x __asm("d0"), WORD y __asm("d1"),
                              WORD w __asm("d2"), WORD h __asm("d3"),
                              UBYTE mask __asm("d4"), RGBFTYPE format __asm("d7"))
{
    bi->BlitTemplateDefault(bi, ri, tmpl, x, y, w, h, mask, format);
    amirfb_push_generic_dirty(bi, ri, x, y, w, h);
}

static void AmirfbBlitPattern(struct BoardInfo *bi __asm("a0"),
                             struct RenderInfo *ri __asm("a1"),
                             struct Pattern *pat __asm("a2"),
                             WORD x __asm("d0"), WORD y __asm("d1"),
                             WORD w __asm("d2"), WORD h __asm("d3"),
                             UBYTE mask __asm("d4"), RGBFTYPE format __asm("d7"))
{
    bi->BlitPatternDefault(bi, ri, pat, x, y, w, h, mask, format);
    amirfb_push_generic_dirty(bi, ri, x, y, w, h);
}

/* struct Line (boardinfo.h) is Bresenham-parameterised (start point +
 * pixel count + per-step deltas/error terms), not simple endpoints, so
 * there's no exact rect to read off it directly. Rather than replicate
 * the stepping algorithm just to compute a dirty bound, use a
 * deliberately generous square of side 2*Length+1 centred on the start
 * point: always a safe superset (the actual line can move at most
 * Length pixels from its start along either axis, by definition), just
 * not a tight one. DrawLine is relatively infrequent in normal GUI use
 * (window borders, drag outlines) compared to FillRect/BlitTemplate, so
 * the extra re-encoded area this costs is a reasonable trade against the
 * risk of a subtle bug in a hand-rolled Bresenham bound. */
static void AmirfbDrawLine(struct BoardInfo *bi __asm("a0"),
                          struct RenderInfo *ri __asm("a1"),
                          struct Line *line __asm("a2"),
                          UBYTE mask __asm("d0"), RGBFTYPE format __asm("d7"))
{
    WORD span;

    bi->DrawLineDefault(bi, ri, line, mask, format);

    span = (WORD)line->Length;
    amirfb_push_generic_dirty(bi, ri, (WORD)(line->X - span), (WORD)(line->Y - span),
                              (WORD)(2 * span + 1), (WORD)(2 * span + 1));
}

/* "PASSWORD=" prefix match + copy, truncating to fit -- no strncmp/strlen
 * under -nostdlib (see libc_compat.c), so a small self-contained scan
 * instead of pulling those in for one caller. */
static void amirfb_parse_password_tooltype(STRPTR *toolTypes)
{
    static const char prefix[] = "PASSWORD=";
    int i;

    g_amirfb_password[0] = '\0';
    if (!toolTypes)
        return;

    for (i = 0; toolTypes[i]; i++) {
        STRPTR tt = toolTypes[i];
        int j, k;

        for (j = 0; prefix[j]; j++) {
            if (tt[j] != prefix[j])
                break;
        }
        if (prefix[j] != '\0')
            continue;   /* this tooltype doesn't start with PASSWORD= */

        for (k = 0; tt[j + k] && k < AMIRFB_PASSWORD_MAXLEN; k++)
            g_amirfb_password[k] = tt[j + k];
        g_amirfb_password[k] = '\0';
        return;
    }
}

/* ---- InitCard ------------------------------------------------------------
 * a1 = ToolTypes: a NULL-terminated STRPTR array (icon do_ToolTypes format;
 * confirmed against PiccoloSD64.card.asm's DACHACK scan loop). MAXMEM/
 * MAXDEPTH tooltype parsing is Phase 3 (issue #12); PASSWORD (issue #14)
 * is read here already since VNC Authentication landed first.
 */
static BOOL InitCard(struct BoardInfo *bi __asm("a0"),
                     STRPTR *toolTypes __asm("a1"),
                     struct CardBase *base __asm("a6"))
{
    int i;

    amirfb_parse_password_tooltype(toolTypes);

    (void)base;

    KPrintF((CONST_STRPTR)"amirfb: InitCard entry\n");

    bi->BoardName             = (char *)LibName;
    /* Unregistered with iComp; BT_Prototype7 is the SDK's designated
     * placeholder for a driver without an assigned permanent BTYPE. */
    bi->BoardType             = BT_Prototype7;
    bi->PaletteChipType       = PCT_Unknown;
    bi->GraphicsControllerType = GCT_Unknown;
    bi->BitsPerCannon         = 8;
    bi->Flags                 = 0;   /* no hardware sprite/interrupt/blitter */
    /* MoniSwitch left at 0 reads as "not set" per P96CheckBoards, and
     * ModeNotAvailable() flags our placeholder mode unavailable (reason
     * 0x2000, undocumented in the NDK's DI_AVAIL_* bits). Experiment:
     * a nonzero placeholder in case an unset switch is read as
     * "no monitor attached". See docs/p1.2-mode-registration-findings.md. */
    bi->MoniSwitch            = 1;
    bi->SoftSpriteFlags       = RGBFF_R5G6B5;
    bi->ChipFlags             = 0;
    bi->CardFlags             = 0;
    bi->RGBFormats            = RGBFF_R5G6B5;

    for (i = 0; i < MAXMODES; i++) {
        bi->MaxHorValue[i]      = 0;
        bi->MaxVerValue[i]      = 0;
        bi->MaxHorResolution[i] = 0;
        bi->MaxVerResolution[i] = 0;
        bi->PixelClockCount[i]  = 0;
    }
    /* MaxHorValue/MaxVerValue are the max TOTAL (including blanking), which
     * must exceed the displayable MaxHorResolution/MaxVerResolution -- a
     * nominal ~5% overhead for sync/blanking, not a real CRTC total since
     * we have no real CRTC. */
    bi->MaxHorValue[HICOLOR]      = AMIRFB_FIXED_WIDTH + 40;
    bi->MaxVerValue[HICOLOR]      = AMIRFB_FIXED_HEIGHT + 28;
    bi->MaxHorResolution[HICOLOR] = AMIRFB_FIXED_WIDTH;
    bi->MaxVerResolution[HICOLOR] = AMIRFB_FIXED_HEIGHT;
    bi->PixelClockCount[HICOLOR]  = 1;

    bi->MaxMemorySize = bi->MemorySize;
    bi->MaxChunkSize  = bi->MemorySize;   /* one contiguous arena, Phase 1 */
    bi->MemoryClock   = 0;                /* not applicable */

    bi->SetSwitch              = AmirfbSetSwitch;
    bi->SetColorArray           = AmirfbSetColorArray;
    bi->SetDAC                  = AmirfbSetDAC;
    bi->SetGC                   = AmirfbSetGC;
    bi->SetPanning               = AmirfbSetPanning;
    bi->CalculateBytesPerRow    = AmirfbCalculateBytesPerRow;
    bi->CalculateMemory         = AmirfbCalculateMemory;
    bi->GetCompatibleFormats    = AmirfbGetCompatibleFormats;
    bi->SetDisplay               = AmirfbSetDisplay;
    bi->ResolvePixelClock        = AmirfbResolvePixelClock;
    bi->GetPixelClock           = AmirfbGetPixelClock;
    bi->SetClock                 = AmirfbSetClock;
    bi->SetMemoryMode            = AmirfbSetMemoryMode;
    bi->SetWriteMask             = AmirfbSetWriteMask;
    bi->SetClearMask             = AmirfbSetClearMask;
    bi->SetReadPlane              = AmirfbSetReadPlane;
    bi->WaitVerticalSync         = AmirfbWaitVerticalSync;
    bi->SetInterrupt              = AmirfbSetInterrupt;
    bi->WaitBlitter               = AmirfbWaitBlitter;
    bi->GetVSyncState            = AmirfbGetVSyncState;
    bi->GetVBeamPos              = AmirfbGetVBeamPos;
    bi->SetDPMSLevel              = AmirfbSetDPMSLevel;
    bi->SetSprite                 = AmirfbSetSprite;
    bi->SetSpritePosition         = AmirfbSetSpritePosition;
    bi->SetSpriteImage           = AmirfbSetSpriteImage;
    bi->SetSpriteColor           = AmirfbSetSpriteColor;
    bi->SetSplitPosition          = AmirfbSetSplitPosition;
    bi->ReInitMemory               = AmirfbReInitMemory;
    bi->AllocCardMemAbs            = AmirfbAllocCardMemAbs;

    bi->FillRect                   = AmirfbFillRect;
    bi->BlitRect                   = AmirfbBlitRect;
    bi->InvertRect                 = AmirfbInvertRect;
    bi->BlitTemplate               = AmirfbBlitTemplate;
    bi->BlitPattern                = AmirfbBlitPattern;
    bi->DrawLine                   = AmirfbDrawLine;

    /* Deliberately untouched: BlitRectNoMaskComplete (cross-surface blit --
     * less common in practice than same-surface BlitRect/BlitTemplate, and
     * a source outside our one visible framebuffer can't become a CopyRect
     * anyway), and the Planar/WriteYUVRect vectors (irrelevant to our
     * chunky-truecolor-only board, which never advertises RGBFB_NONE).
     * Direct CPU writes under LockBitMap are a different, harder problem
     * entirely -- proposal's own "one genuinely hard problem" section --
     * solved by tile-hashing (Phase 3), not by hooking more render
     * vectors by hand. */

    /* Without this, the board initialises but advertises no usable mode
     * (ModeList/p96AllocModeListTags show nothing) -- see the
     * verification note atop this file. A failed allocation here is not
     * fatal to the board existing, just to it being useful; degrade
     * rather than fail InitCard outright. */
    if (!AmirfbRegisterResolution(bi))
        KPrintF((CONST_STRPTR)"amirfb: InitCard: no usable mode registered\n");

    /* P1.3: spawn the RFB server process (docs/proposal.md "Execution
     * model" -- card hooks/InitCard never touch the network themselves;
     * everything from here on runs in this separate process). A failed
     * spawn degrades the same way a failed resolution registration does:
     * the board still exists, it just has nothing serving it. */
    if (!DOSBase)
        DOSBase = (struct DosLibrary *)OpenLibrary((STRPTR)"dos.library", 37);
    if (DOSBase) {
        struct Process *server;

        AmirfbServerSetFramebuffer(bi->MemoryBase);
        /* NP_WindowPtr/NP_ConsoleTask default to "same as parent" -- and
         * the parent here is whatever boot-time process is running
         * InitCard (the monitor-loading context), NOT a real caller of
         * ours. Left at default, the server process inherits that
         * context, which manifested live as Intuition refusing to reset
         * the Workbench screen ("please close: AmigaDOS, Software
         * Failure") because of a pending lock traced back to this
         * inheritance. NP_WindowPtr=-1 is the standard AmigaDOS idiom for
         * a headless background task: no DOS error requesters, no window
         * association at all. */
        server = (struct Process *)CreateNewProcTags(
            NP_Entry,     (ULONG)AmirfbServerTask,
            NP_Name,      (ULONG)"AmiRFB Server",
            NP_Priority,  0,
            NP_StackSize, 8192,
            NP_WindowPtr, (ULONG)-1,
            TAG_DONE);
        if (!server)
            KPrintF((CONST_STRPTR)"amirfb: InitCard: CreateNewProcTags failed, no RFB server\n");
    } else {
        KPrintF((CONST_STRPTR)"amirfb: InitCard: dos.library open failed, no RFB server\n");
    }

    return TRUE;
}

/* ---- standard AUTOINIT library boilerplate ----------------------------- */

static struct CardBase *
LibInit(struct CardBase *base    __asm("d0"),
        BPTR             seglist __asm("a0"),
        struct ExecBase *sysbase __asm("a6"))
{
    SysBase        = sysbase;
    base->ExecBase = sysbase;
    base->SegList  = (APTR)seglist;  /* CardBase.SegList is APTR, not BPTR */
    return base;
}

static struct CardBase *
LibOpen(struct CardBase *base __asm("a6"))
{
    base->LibBase.lib_OpenCnt++;
    base->LibBase.lib_Flags &= ~LIBF_DELEXP;
    return base;
}

static BPTR
LibExpungeInternal(struct CardBase *base)
{
    BPTR seglist;

    if (base->LibBase.lib_OpenCnt) {
        base->LibBase.lib_Flags |= LIBF_DELEXP;
        return (BPTR)0;
    }

    seglist = (BPTR)base->SegList;
    Remove((struct Node *)base);
    FreeMem((char *)base - base->LibBase.lib_NegSize,
            (ULONG)(base->LibBase.lib_NegSize + base->LibBase.lib_PosSize));
    return seglist;
}

static BPTR
LibClose(struct CardBase *base __asm("a6"))
{
    if (--base->LibBase.lib_OpenCnt == 0 &&
        (base->LibBase.lib_Flags & LIBF_DELEXP))
        return LibExpungeInternal(base);
    return (BPTR)0;
}

static BPTR
LibExpunge(struct CardBase *base __asm("a6"))
{
    return LibExpungeInternal(base);
}

static ULONG
LibReserved(void)
{
    return 0;
}

static const APTR FuncTab[] = {
    (APTR)LibOpen,
    (APTR)LibClose,
    (APTR)LibExpunge,
    (APTR)LibReserved,
    (APTR)FindCard,     /* -30 */
    (APTR)InitCard,     /* -36 */
    (APTR)-1
};

static const ULONG InitTab[4] = {
    sizeof(struct CardBase),
    (ULONG)FuncTab,
    (ULONG)0,
    (ULONG)LibInit
};

static const struct Resident ROMTag;   /* self-ref for rt_MatchTag */

static const struct Resident ROMTag = {
    RTC_MATCHWORD,
    (struct Resident *)&ROMTag,
    (APTR)(&ROMTag + 1),
    RTF_AUTOINIT,
    LIBVERSION,
    NT_LIBRARY,
    0,
    (char *)LibName,
    (char *)LibIdString,
    (APTR)InitTab
};
