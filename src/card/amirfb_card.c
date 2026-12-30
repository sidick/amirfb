/*
 * amirfb_card.c -- amirfb.card: the Picasso96 virtual board driver.
 *
 * A standard Exec AUTOINIT library, loaded by rtg.library from
 * LIBS:Picasso96/amirfb.card when a monitor icon carries BOARDTYPE=amirfb
 * (docs/implementation-plan.md P1.2/P1.3 -- we ship no monitor binary of
 * our own; see issue #2/#3). Library boilerplate (ROMTag/AUTOINIT/
 * Open-Close-Expunge) follows the same pattern already proven to work
 * for this exact toolchain.
 *
 * Vector-call convention throughout (docs/reference-boardinfo-abi.md
 * SS4/SS1): every BoardInfo vector takes a0 = struct BoardInfo *; a6 is
 * NEVER a valid library base in that context (per-instance state lives in
 * BoardInfo, e.g. CardData[16], not in library globals). FindCard/InitCard
 * are ordinary library calls, so THEY do receive a6 = our CardBase.
 * That's the general ABI rule; this driver deliberately does NOT follow
 * it for its own per-board state (g_amirfb_password/g_amirfb_active_
 * geometry below, g_framebuffer/g_dirty_queue/g_tile_hashes in
 * src/amiga/rfb_server.c) -- see the comment at g_amirfb_password's
 * declaration below for why (issue #52).
 *
 * Phase 1 scope (P1.2): FindCard reserves a fixed-size fast-RAM arena;
 * InitCard implements every vector the ABI marks as "driver
 * responsibility, no *Default" -- real logic where it affects correctness
 * (CalculateBytesPerRow, ResolvePixelClock/GetPixelClock), safe no-ops
 * elsewhere, documented per vector. No render vectors are touched: they
 * stay pointed at the core's *Default CPU renderers
 * (docs/reference-boardinfo-abi.md SS5), so this driver draws correctly
 * with zero acceleration -- exactly the minimal-driver contract the ABI
 * describes.
 *
 * Multiple resolutions (issue #29, 2026-07-26): InitCard now registers
 * three modes (g_modes below) at the one fixed R5G6B5 depth, not just
 * 800x600 -- the card hooks capture whichever the core actually activates
 * into g_amirfb_active_geometry (amirfb_card.h), which the RFB server
 * task reads instead of a compile-time constant. Colour-depth changes
 * (8-bit CLUT, issue #11) are a separate, later increment.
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
 * silently fell back to system RAM. The arena is now a real 2MB minimum
 * (matching the proposal's own MAXMEM example for this resolution/depth;
 * budget-driven beyond that minimum is issue #12, see
 * AMIRFB_ARENA_MIN_SIZE in amirfb_card.h), decoupled from
 * AMIRFB_FRAMEBUFFER_SIZE (the exact bytes the RFB server sends).
 * Verified live end-to-end: real graphics (p96RectFill colour
 * bands) drawn into a screen on our board's actual VRAM, read back
 * byte-exact over a live RFB connection -- ISONBOARD=1, BOARDMEMBASE ==
 * bi->MemoryBase exactly (the single bitmap lands at arena offset 0, no
 * further offset math needed for Phase 1's one-screen assumption).
 *
 * Phase 1's "a VNC client shows real rendered content" goal is now fully
 * demonstrated end-to-end. Remaining Phase 1 work is P1.4 (formalize the
 * amiberry test harness), not anything in this file.
 *
 * SUPERSEDED (issue #44, 2026-08-11): the bi->ResolutionsList approach
 * this whole section describes got a mode enumerable and openable, but
 * issue #28 later found live that it never gets the actual
 * SetGC/SetPanning/pixel-clock activation vectors to fire -- only a mode
 * sourced from Devs:Picasso96Settings does, confirmed authoritative
 * against the real iComp reference driver (zero ResolutionsList
 * references anywhere in it). AmirfbRegisterResolution() and
 * AmirfbRegisterOneResolution() are gone; see the "Resolution table"
 * comment further down (near g_modes[]) for the current mechanism. Left
 * this whole history in place rather than rewriting it, since it's a
 * real record of what was tried and why, not just now-wrong advice.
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
#include <dos/var.h>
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

/* Deliberate deviation from the "per-instance state lives in BoardInfo,
 * not library globals" rule stated at the top of this file (issue #52):
 * g_amirfb_password/g_amirfb_active_geometry here, and g_framebuffer/
 * g_dirty_queue/g_tile_hashes in src/amiga/rfb_server.c, are all plain
 * globals in this resident segment, not bi->CardData[16] fields. Two
 * independent reasons, either one sufficient on its own:
 *
 *   1. Reachability: bi->CardData is only reachable from code holding a
 *      valid BoardInfo*, which every card hook receives (a0) but the
 *      separately-spawned RFB server process never does -- it isn't
 *      invoked through the BoardInfo function table at all (see
 *      CreateNewProcTags in InitCard). Routing it through CardData would
 *      still require handing the server process a BoardInfo* somehow,
 *      which just relocates the "how do two contexts share state"
 *      problem rather than solving it -- and AmigaOS has no per-process
 *      address space isolation to route around in the first place: any
 *      resident data segment (this one included) is already reachable
 *      from every task/process in the system with no pointer-threading
 *      needed, which is exactly why DOSBase above is a plain global too
 *      ("the spawned server process's Delay() reuses it... since it
 *      shares this same resident data segment").
 *   2. Capacity: CardData is a fixed ULONG[16], 64 bytes total. The
 *      state that actually needs sharing does not fit: g_dirty_queue
 *      alone is ~660 bytes (32 dirty_rec slots), g_tile_hashes up to
 *      ~3KB at max resolution (AMIRFB_TILE_HASH_MAX_TILES uint32_t
 *      hashes) -- roughly 60x over budget combined. CardData's real
 *      purpose (letting rtg.library load several instances of one
 *      driver for several boards without their state colliding) doesn't
 *      even apply here regardless of size: this driver only ever
 *      supports being loaded for a single board.
 *
 * Considered and rejected while reviewing this: moving to CardData
 * wouldn't actually reduce global-state usage, since the server process
 * would still need at least one global (a captured BoardInfo*) to reach
 * it -- it would only add a level of indirection and a hard size
 * ceiling the real state already exceeds, for no isolation benefit a
 * single-board driver can use. Globals are correct here, not merely
 * convenient. */
char g_amirfb_password[AMIRFB_PASSWORD_MAXLEN + 1];

/* See amirfb_card.h -- same shared-globals discipline as g_amirfb_password
 * just above. */
UWORD g_amirfb_rfb_port = AMIRFB_RFB_PORT_DEFAULT;

/* g_modes[0]'s dimensions -- sane default before the card hooks have ever
 * captured a real activation (see amirfb_card.h -- packed, not two
 * separate UWORDs, so every update is a single atomic store). */
ULONG g_amirfb_active_geometry =
    AMIRFB_PACK_GEOMETRY(AMIRFB_DEFAULT_WIDTH, AMIRFB_DEFAULT_HEIGHT, 2);

/* issue #62: 0 until the board has been drawn to for the first time since
 * load -- set to 1 by SetGC and by every render hook (the same call sites
 * that capture active geometry). While 0, the shadow framebuffer is just
 * the MEMF_CLEAR-zeroed arena (a black screen), so the RFB server shows
 * the "no Amiga screen active" splash instead, to tell a connecting user
 * the driver is alive and idle rather than hung. A plain resident global
 * read by the server task, same pattern/rationale as
 * g_amirfb_active_geometry above (issue #52). Never reset to 0: once a
 * screen has ever opened, real content (even if a later-closed screen
 * left it black) is more honest than reverting to the splash. */
UWORD g_amirfb_board_active;

/* issue #63: the DISPLAYED screen's framebuffer base -- published by
 * AmirfbSetPanning (the one activation vector that carries the bitmap's
 * address; SetGC's ModeInfo has no address at all), consumed by the render
 * hooks' "is this op against the visible screen?" gates and by the RFB
 * server task. P96 places each simultaneously-open screen's bitmap at its
 * own offset inside our arena (confirmed live: ScreenMode Prefs' Test
 * screen landed at MemoryBase+0xEA610 while Workbench stayed at
 * MemoryBase), so the old hardwired bi->MemoryBase gate went stale the
 * moment a second screen activated. A single aligned 32-bit store/load is
 * atomic on 68020+, so no Disable() is needed on either side; the brief
 * (new-geometry, old-base) window between SetGC and SetPanning during one
 * activation is handled consumer-side (rfb_server.c snapshots + bounds
 * clamp + full-frame-on-change), not with a lock. NULL until InitCard
 * points it at bi->MemoryBase (the pre-first-activation default the
 * splash-era arena content lives at). Same issue-#52 resident-global
 * pattern as everything above. */
UBYTE * volatile g_amirfb_active_fb;

/* rtg.library's lib_Version, captured in InitCard (0 until then / if not
 * found). Some BoardInfo vector *parameters* only exist from specific P96
 * releases (iComp wiki version table, issue #20) -- on older cores the
 * register they'd arrive in is just uninitialised caller state, so those
 * parameters must be version-gated, not sanity-checked. The free
 * baseline reports 40.x (40.3945 verified live); the iComp line is 41+
 * (P96 2.4.0 == V41 per the wiki's EnableSoftSprite entry). */
static UWORD g_amirfb_rtg_version;

/* CalculateBytesPerRow's ModeInfo/height parameters were added in P96
 * 3.3.1. We can't yet map "3.3.1" to an exact lib_Version/lib_Revision
 * (needs verifying on a real iComp install -- issue #20), so gate at the
 * iComp line's floor: v40 and below definitely lack the parameter and
 * must never read a1. The unverified early-3.x window (pre-3.3.1, still
 * v41+) is covered by the in-gate range check below -- and misgating
 * towards "no" costs nothing, since amirfb_capture_active_geometry works
 * on every version. */
#define AMIRFB_RTG_VERSION_CBPR_HAS_MODEINFO 41

/* ---- identity ---------------------------------------------------------- */

const char LibName[]     = "amirfb.card";
static const char LibIdString[] = AMIRFB_VERSTRING "\r\n";

#define LIBVERSION  0
#define LIBREVISION 1

/* ---- Resolution table (width -> height lookup only, issue #44) ---------
 * SUPERSEDED (issue #44, 2026-08-11): this driver used to build its own
 * struct LibResolution/ModeInfo pairs and AddTail() them onto
 * bi->ResolutionsList here (issue #29's approach, itself built on
 * settings.h's "only used within rtg.library" comment -- see this file's
 * top-of-file history comment for that whole earlier investigation).
 * That got a mode enumerable and openable, but issue #28 later found
 * live that a ResolutionsList-registered mode NEVER gets the
 * SetGC/SetPanning/pixel-clock activation vector group to actually fire
 * -- only a mode sourced from Devs:Picasso96Settings does. Confirmed
 * authoritative: the official iComp P96CardDevelop SDK's own real,
 * shipped reference driver (PiccoloSD64.card.asm) has zero references to
 * ResolutionsList or AttachSettings anywhere -- resolution/mode
 * provisioning is entirely Devs:Picasso96Settings' job, never a card
 * driver's. Confirmed live (issue #44) that a plain, statically-shipped
 * settings file (no GUI, no AttachSettings CLI needed -- tools/
 * make_settings.py) is sufficient, matching real precedent (MNT
 * Research's ZZ9000/VA2000 drivers both ship exactly this in their
 * installers, under the same BT_uaegfx masquerade this driver uses).
 * Also confirmed live: a settings-file entry reusing the same DisplayID
 * base as an old ResolutionsList registration hangs boot at an
 * unrenderable P96 error requester -- do not reintroduce
 * AmirfbRegisterResolution() and a shipped settings file covering the
 * same modes at the same time.
 *
 * g_modes[] survives purely as amirfb_capture_active_geometry()'s
 * stride->mode lookup table -- keep it in sync with whatever modes
 * tools/make_settings.py actually ships, by hand; the two are no longer
 * coupled by shared code now that registration itself is gone.
 *
 * bytesperpixel (issue #11, 8-bit CLUT): added alongside width/height so
 * amirfb_capture_active_geometry can identify the active mode AND its
 * pixel format from render-op stride alone. The distinctness invariant
 * (originally issue #38's "distinct widths") is now on STRIDE
 * (width*bytesperpixel) -- see the table's own comment below. */
struct amirfb_mode {
    UWORD width, height;
    UBYTE bytesperpixel;
};

/* Single source of truth for a mode's PixelClock, read by the live
 * AmirfbResolvePixelClock/AmirfbGetPixelClock vectors (also mirrored in
 * tools/make_settings.py's own MIHD pixel-clock values -- keep the two
 * in sync by hand, same as g_modes[] above). Used to also double as the
 * registration-time PixelClock before issue #44 removed registration;
 * kept exactly as-is (issue #51 already fixed a real mismatch here) since
 * the live vectors still need it. */
#define AMIRFB_MODE_PIXELCLOCK(w, h) ((ULONG)(w) * (ULONG)(h) * 60)

/* Adding/enlarging a mode? AMIRFB_MAX_WIDTH/HEIGHT (amirfb_card.h) must
 * be updated to match the new largest entry -- they're compile-time
 * constants for InitCard's capability ceiling and the RFB server's
 * static g_tile_hashes array, so they can't just be computed from this
 * table at runtime. */
/* Every resolution at BOTH depths (issue #11 follow-up, per Simon:
 * "some people will want higher res 8 bit screens for speed") -- one
 * 16-bit and one 8-bit CLUT entry per geometry. Strides
 * (width*bytesperpixel: 1600/1280/2048 vs 800/640/1024) are all
 * distinct across the whole table, which is what keeps
 * amirfb_capture_active_geometry's stride-only matching unambiguous;
 * verify that property by hand when adding entries. Note (width,
 * height) alone no longer identifies a mode -- which is exactly why
 * bytesperpixel travels inside the packed g_amirfb_active_geometry
 * word now (AMIRFB_GEOMETRY_BPP, amirfb_card.h) instead of being
 * looked up from dimensions.
 *
 * A CLUT screen must still be >= 640 wide to be Workbench-usable:
 * found live that Workbench silently refuses to reopen on anything
 * narrower than its own 640x200 minimum (shown right in ScreenMode
 * Prefs' properties panel) and quietly falls back to the previous
 * mode -- an early 320x256 CLUT entry "didn't activate" for exactly
 * that reason, no P96 or driver involvement at all. All three shipped
 * geometries clear that bar. */
/* Within each stride-sharing group (all the 640-wide entries at one
 * depth, and 640x480@16 vs 1280x720@8, both stride 1280), the FIRST
 * entry is what amirfb_capture_active_geometry's fallback picks when
 * SetGC hasn't spoken -- keep the classic/most-likely candidate first
 * (640x480, then the native twins; see issue #58). */
static const struct amirfb_mode g_modes[] = {
    { 800,  600,  2 }, /* unchanged from P1/P2 -- R5G6B5 */
    { 640,  480,  2 },
    { 1024, 768,  2 },
    { 960,  540,  2 }, /* quarter-1080p: scales cleanly 2x to 1920x1080 in
                        * any client-side scaler (Simon's suggestion) */
    { 1280, 720,  2 }, /* 720p (issue #58 made stride collisions legal) */
    { 640,  512,  2 }, /* native-geometry twins (issue #19 design note):
                        * PAL ilace / PAL / NTSC ilace / NTSC hires -- all
                        * >= Workbench's own 640x200 minimum, so usable as
                        * plain desktop modes today too, and small = fast */
    { 640,  256,  2 },
    { 640,  400,  2 },
    { 640,  200,  2 },
    { 800,  600,  1 }, /* issue #11: 8-bit CLUT */
    { 640,  480,  1 },
    { 1024, 768,  1 },
    { 960,  540,  1 },
    { 1280, 720,  1 },
    { 640,  512,  1 },
    { 640,  256,  1 },
    { 640,  400,  1 },
    { 640,  200,  1 },
};
#define AMIRFB_NUM_MODES (sizeof(g_modes) / sizeof(g_modes[0]))

/* ---- FindCard / InitCard ------------------------------------------------
 * Standard AmigaOS library calls: a6 = struct CardBase * (our library
 * base). Unlike the BoardInfo vectors below, these DO get a valid a6.
 */

/* ENV:AmiRFB/MAXMEM, whole KB, decimal only -- deliberately minimal (no
 * sign, no suffix letters like "M"/"K") since this is meant to be
 * machine-written by a future prefs editor (issue #18) as much as
 * hand-typed; a fixed, unambiguous format is easier for both. Returns 0
 * (caller's cue to fall back to the default) on anything not a plain
 * non-empty run of digits, INCLUDING a leading '-' -- silently accepting
 * "-5" as some wrapped-around huge KB value would be far worse than just
 * falling back. */
static ULONG amirfb_parse_kb(const char *s)
{
    ULONG v = 0;
    if (!s || !*s)
        return 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9')
            return 0;
        if (v <= AMIRFB_ARENA_MAX_SIZE / 1024)   /* saturate, don't wrap */
            v = v * 10 + (ULONG)(*s - '0');
    }
    return v;
}

/* KB budget -> arena size, clamped. Compares in KB so that a huge value
 * can't wrap to a small one when multiplied out to bytes. */
static ULONG amirfb_arena_size_from_kb(ULONG kb)
{
    if (kb < AMIRFB_ARENA_MIN_SIZE / 1024) return AMIRFB_ARENA_MIN_SIZE;
    if (kb > AMIRFB_ARENA_MAX_SIZE / 1024) return AMIRFB_ARENA_MAX_SIZE;
    return kb * 1024UL;
}

/* issue #12: bi->MemorySize sized from ENV:AmiRFB/MAXMEM (GetVar,
 * GVF_GLOBAL_ONLY -- same ENV:/ENVARC: convention as
 * ~/src/amiauth/src/amiga/prefs.c) if set, else a conservative default
 * (1/4 of the largest free fast-RAM block), either way clamped to
 * [AMIRFB_ARENA_MIN_SIZE, AMIRFB_ARENA_MAX_SIZE] (amirfb_card.h). Opens
 * DOSBase itself if not already open -- FindCard runs before InitCard's
 * own DOSBase open, so it can't assume that's happened yet; leaves it
 * open on success (InitCard's own "if (!DOSBase)" check then just skips
 * re-opening, same global, same resident segment).
 *
 * A MAXMEM= ToolType overrides this, but only later, in InitCard -- see
 * amirfb_apply_maxmem_tooltype. */
static ULONG amirfb_compute_arena_size(void)
{
    char buf[16];
    ULONG kb, size;

    if (!DOSBase)
        DOSBase = (struct DosLibrary *)OpenLibrary((STRPTR)"dos.library", 37);

    if (DOSBase) {
        LONG len = GetVar((STRPTR)"AmiRFB/MAXMEM", (STRPTR)buf,
                          (LONG)sizeof(buf) - 1, GVF_GLOBAL_ONLY);
        if (len > 0) {
            buf[len] = '\0';
            kb = amirfb_parse_kb(buf);
            if (kb > 0)
                return amirfb_arena_size_from_kb(kb);
        }
    }

    size = AvailMem(MEMF_FAST | MEMF_LARGEST) / AMIRFB_ARENA_DEFAULT_FRACTION;
    if (size < AMIRFB_ARENA_MIN_SIZE) size = AMIRFB_ARENA_MIN_SIZE;
    if (size > AMIRFB_ARENA_MAX_SIZE) size = AMIRFB_ARENA_MAX_SIZE;
    return size;
}

/* issue #35: pre-armed recovery escape hatch. ENVARC:AmiRFB/SAFEMODE
 * (presence, not content -- `Echo 1 >ENVARC:AmiRFB/SAFEMODE` to arm,
 * delete the file to disarm) makes FindCard fail cleanly, the same
 * degraded-but-not-fatal path an AllocMem failure already takes (see the
 * comment above that call below): the board doesn't register at all,
 * P96/Workbench falls back to whatever other display is available.
 *
 * Deliberately NOT a boot-time held-key-combo (the issue's original
 * idea): InitCard runs before input.device is necessarily up, and
 * reading a combo that early would mean raw CIA/POTGO register access --
 * real hardware-register programming this driver doesn't otherwise do,
 * for a recovery path that only needs to work occasionally. This is the
 * "I anticipate trouble and can still reach a Shell right now" case
 * (e.g. about to test a new ScreenMode); it does NOT cover "already
 * stuck with no way in" -- that's still the pre-existing manual path
 * (hold both mouse buttons at boot -> Early Startup Control -> disable
 * amirfb.card), unaffected by this. A held-combo mechanism for that case
 * remains open if it's ever needed badly enough to justify the
 * hardware-register work. */
static BOOL amirfb_safe_mode_requested(void)
{
    char buf[4];

    if (!DOSBase)
        DOSBase = (struct DosLibrary *)OpenLibrary((STRPTR)"dos.library", 37);
    if (!DOSBase)
        return FALSE;

    return GetVar((STRPTR)"AmiRFB/SAFEMODE", (STRPTR)buf,
                 (LONG)sizeof(buf), GVF_GLOBAL_ONLY) >= 0;
}

/* No ToolTypes parameter, although the current P96 docs pass them in a1:
 * confirmed live and by disassembly (issue #105) that free P96's
 * rtg.library 40.3945 never loads a1 before this call, so it holds an
 * unrelated value there. 43.760 does pass them. InitCard gets valid
 * ToolTypes on both, so anything ToolType-driven belongs there. */
static BOOL FindCard(struct BoardInfo *bi __asm("a0"),
                     struct CardBase *base __asm("a6"))
{
    APTR arena;
    ULONG arena_size;

    (void)base;

    if (amirfb_safe_mode_requested()) {
        KPrintF((CONST_STRPTR)"amirfb: FindCard: ENVARC:AmiRFB/SAFEMODE set, "
                "skipping board registration\n");
        return FALSE;
    }

    /* We ARE the "hardware": no expansion-bus probe (contrast
     * PiccoloSD64.card.asm's FindConfigDev loop, which is real-Zorro-only).
     * Reserve the shadow framebuffer arena from fast RAM, per the minimum
     * system requirement in docs/proposal.md ("4MB fast minimum"). Failing
     * that requirement cleanly (FindCard returns FALSE) is correct: a
     * machine without it does not meet our floor. */
    arena_size = amirfb_compute_arena_size();
    arena = AllocMem(arena_size, MEMF_FAST | MEMF_CLEAR);
    if (!arena) {
        KPrintF((CONST_STRPTR)"amirfb: FindCard: AllocMem(%ld) failed\n",
                (LONG)arena_size);
        return FALSE;
    }

    bi->MemoryBase   = (UBYTE *)arena;
    bi->MemoryIOBase = (UBYTE *)arena;  /* no secondary/banked aperture */
    bi->MemorySize   = arena_size;
    bi->RegisterBase = NULL;            /* no MMIO -- pure software board */

    /* issue #34 (observation 7): this arena is deliberately never freed --
     * there is no bi->FreeCard-style vector to hook, and a real board's
     * VRAM isn't "freed" when its driver's use of it ends either, so this
     * matches real hardware's own lifetime contract rather than being an
     * oversight. The one theoretical leak this doesn't cover -- FindCard
     * succeeding but the caller (rtg.library) never calling InitCard at
     * all, e.g. some other validation of ITS OWN failing first -- has no
     * vector for us to observe or react to either; accepted as an
     * unreachable-in-practice edge case (same "dormant in practice"
     * class as LibExpungeInternal's own comment below), not fixed here. */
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

/* issue #11: on a real board this loads bi->CLUT[start..start+count) into
 * hardware DAC registers (confirmed against the real P96CardDevelop
 * reference driver, CirrusGD5434.chip.asm -- purely a register-programming
 * routine, zero RenderInfo/dirty-tracking interaction on real hardware).
 * We have no DAC, but we DO need this event: it's the only signal a
 * CLUT screen's palette has changed at all (see dirty_queue.h's own
 * DIRTY_OP_PALETTE comment) -- P96 core never routes a palette-only
 * change through FillRect/BlitRect/etc, so without this hook a colour
 * change (colour cycling being the documented pathological case) would
 * be completely invisible to the RFB side.
 *
 * Flattens bi->CLUT (struct CLUTEntry, boardinfo.h) into plain R,G,B
 * UBYTE triples for AmirfbServerUpdateClut (rfb_server.h doesn't pull in
 * the P96 SDK headers). `buf` is static, not a stack local, matching the
 * established stack-overflow lesson from issue #30's amirfb_poll_cursor
 * (this driver's card hooks run "sometimes at interrupt time" deep in
 * whatever call chain triggered them, against the Amiga shell's ~4KB
 * stack) -- 256*3=768 bytes here is smaller than that bug's ~3.3KB, but
 * there's no reason to risk it again for a buffer with no need to be a
 * local at all.
 *
 * Then pushes one full-screen DIRTY_OP_PALETTE record so the RFB server
 * re-encodes from the shadow buffer against the now-current palette --
 * per the issue's own framing, a palette-only change dirties the full
 * screen (every CLUT pixel's apparent colour can change at once), not
 * just the CLUT indices actually written by whatever drew them. */
static void AmirfbSetColorArray(struct BoardInfo *bi __asm("a0"),
                                UWORD start __asm("d0"),
                                UWORD count __asm("d1"))
{
    static UBYTE buf[AMIRFB_CLUT_ENTRIES * 3];
    UWORD i, n;
    ULONG geom;
    dirty_rec rec;

    if (start >= AMIRFB_CLUT_ENTRIES)
        return;
    n = count;
    if ((ULONG)start + n > AMIRFB_CLUT_ENTRIES)
        n = (UWORD)(AMIRFB_CLUT_ENTRIES - start);

    for (i = 0; i < n; i++) {
        buf[i * 3 + 0] = bi->CLUT[start + i].Red;
        buf[i * 3 + 1] = bi->CLUT[start + i].Green;
        buf[i * 3 + 2] = bi->CLUT[start + i].Blue;
    }
    AmirfbServerUpdateClut(start, n, buf);

    geom = g_amirfb_active_geometry;
    memset(&rec, 0, sizeof(rec));
    rec.op = DIRTY_OP_PALETTE;
    rec.x  = 0;
    rec.y  = 0;
    rec.w  = AMIRFB_GEOMETRY_WIDTH(geom);
    rec.h  = AMIRFB_GEOMETRY_HEIGHT(geom);
    AmirfbServerPushDirty(&rec);
}

/* No real RAMDAC to reconfigure. */
static void AmirfbSetDAC(struct BoardInfo *bi __asm("a0"),
                         UWORD unused __asm("d0"),
                         RGBFTYPE format __asm("d7"))
{
    (void)bi; (void)unused; (void)format;
}

/* No CRTC to program (we have no real one) -- but this is now the
 * PRIMARY active-geometry/depth capture source (issue #58, the ZZ9000
 * driver's own pattern: its SetGC stores the received ModeInfo and
 * nothing ever infers geometry from render ops).
 *
 * History, because this reversed twice: issue #29's live testing
 * (2026-07-25/26) found SetGC never invoked at all, on both free 40.x
 * and real iComp 3.6.2 -- TRUE AT THE TIME, but only because no
 * settings-attached mode existed yet: the issue-#44 fix (shipped
 * Devs:Picasso96Settings under the BT_uaegfx masquerade) made the whole
 * activation vector group live, and since then SetGC demonstrably fires
 * for every activation including the boot-time first one (probe traces,
 * 2026-08-11, free 40.x). The render-op stride capture
 * (amirfb_capture_active_geometry below) is demoted to a fallback that
 * never overrides a geometry whose stride already matches -- which is
 * what allows several modes to share a stride (native-twin geometries,
 * issue #58) with SetGC's answer as the tiebreaker.
 *
 * Bounds-checked the same way AmirfbCalculateBytesPerRow is (2026-07-27:
 * found this one WASN'T actually, despite an earlier comment claiming it
 * was -- mi->Width/Height fed straight into g_amirfb_active_geometry
 * unconditionally. An out-of-range width/height would overflow
 * rfb_server.c's g_tile_hashes[], which is fixed-sized for
 * AMIRFB_MAX_WIDTH/HEIGHT on the documented invariant that
 * tile_hash_scan() is only ever called with bounds-checked geometry). */
static void AmirfbSetGC(struct BoardInfo *bi __asm("a0"),
                        struct ModeInfo *mi __asm("a1"),
                        BOOL border __asm("d0"))
{
    (void)bi; (void)border;
    if (mi && mi->Width > 0 && mi->Width <= AMIRFB_MAX_WIDTH &&
        mi->Height > 0 && mi->Height <= AMIRFB_MAX_HEIGHT) {
        /* mi->Depth distinguishes the CLUT variant of a resolution from
         * its 16-bit twin (issue #11 follow-up: every geometry exists at
         * both depths now, so dimensions alone can't). */
        g_amirfb_active_geometry =
            AMIRFB_PACK_GEOMETRY(mi->Width, mi->Height, mi->Depth <= 8 ? 1 : 2);
        g_amirfb_board_active = 1;   /* issue #62: a mode is being activated */
    }
}

/* issue #63: the one activation vector that carries the DISPLAYED
 * bitmap's address (a1) -- P96 calls it on every screen activation, in
 * the SetGC -> SetColorArray -> SetPanning -> SetSwitch -> SetDisplay
 * sequence (confirmed live on free 40.x, 2026-08-11: fired at boot with
 * a1 == MemoryBase, again with a distinct in-arena address when
 * ScreenMode Prefs' Test screen activated, and again with the old
 * address when that screen closed). Publishes a1 to g_amirfb_active_fb
 * so the render-hook gates and the RFB server follow whichever screen
 * is actually being displayed, instead of being hardwired to the
 * first-opened screen at bi->MemoryBase.
 *
 * Parameter order below mirrors include/p96sdk/boardinfo.h positionally
 * (d0, d3, d1, d2, d7) -- register tags make the *calling* convention
 * order-independent, but plain-C function-pointer-type compatibility is
 * positional, so this must match the header's declaration order exactly
 * or the bi->SetPanning assignment below silently mistypes the pointer.
 * d3 settled live (issue #65): two internal references disagreed --
 * gotchas #4 claimed no d3 argument exists at all, functions-core.md's
 * disassembly claimed d3 == bitmap height. Neither: live trace across
 * two differently-sized modes gave d3=799 at width=800 and d3=639 at
 * width=640 -- d3 is max_x, the bitmap's rightmost valid column
 * (width - 1), unrelated to height. Still unused here (max_x isn't
 * needed for base/offset tracking), but named accurately now. */
static void AmirfbSetPanning(struct BoardInfo *bi __asm("a0"),
                             UBYTE *memory __asm("a1"),
                             UWORD width __asm("d0"),
                             UWORD max_x __asm("d3"),
                             WORD xoffset __asm("d1"),
                             WORD yoffset __asm("d2"),
                             RGBFTYPE format __asm("d7"))
{
    ULONG geom, frame_bytes;

    (void)max_x; (void)format;

    /* Documented driver obligation (functions-core.md: "must copy d1/d2
     * into bi->XOffset/YOffset, or sprite positioning breaks"). */
    bi->XOffset = xoffset;
    bi->YOffset = yoffset;

    /* SetGC precedes SetPanning within one activation sequence, so the
     * packed geometry is fresh for this screen by the time we're called. */
    geom = g_amirfb_active_geometry;

    /* Virtual desktop / autoscroll (issue #64, per Simon: disable rather
     * than support). On P96 3.3.1+/V44 the oversized screen never gets
     * this far -- AmirfbCalculateBytesPerRow refuses its allocation. On
     * the free 40.x baseline that refusal is impossible (no ModeInfo
     * parameter exists there to tell a screen bitmap from an off-screen
     * one), so when an oversized bitmap IS displayed, adopt its real
     * width as the served geometry: d0 is the bitmap's actual scan-out
     * stride in pixels, so serving d0 x mode-height shows the full
     * desktop width unsheared (mode-height top slice vertically) --
     * and, critically, keeps the geometry's stride consistent with the
     * render ops' real BytesPerRow, so amirfb_capture_active_geometry's
     * stride fallback can't misidentify the mode (observed live
     * 2026-08-11: a 1024-wide desktop on the 800x600 mode got
     * misdetected as 1024x768, whose over-tall scan read past the
     * bitmap and whose misannounced width opened the path to a guest
     * wedge via out-of-viewport pointer injection). Nonzero pan offsets
     * stay unsupported (the full width is served anyway, and
     * bi->XOffset/YOffset are stored above per contract). */
    if (width != AMIRFB_GEOMETRY_WIDTH(geom)) {
        if (width > 0 && width <= AMIRFB_MAX_WIDTH) {
            geom = AMIRFB_PACK_GEOMETRY(width, AMIRFB_GEOMETRY_HEIGHT(geom),
                                        AMIRFB_GEOMETRY_BPP(geom));
            g_amirfb_active_geometry = geom;
            KPrintF((CONST_STRPTR)"amirfb: SetPanning: virtual desktop -- "
                    "serving full bitmap width %ld (mode-height slice)\n",
                    (LONG)width);
        } else {
            /* Wider than the tile-hash arrays are sized for: cannot be
             * served at its real stride, and serving at the mode width
             * would shear -- keep the previous screen's base/geometry
             * (stale but coherent) rather than corrupt. */
            KPrintF((CONST_STRPTR)"amirfb: SetPanning: bitmap width %ld "
                    "exceeds max %ld -- not tracking this screen\n",
                    (LONG)width, (LONG)AMIRFB_MAX_WIDTH);
            return;
        }
    }
    if (xoffset != 0 || yoffset != 0)
        KPrintF((CONST_STRPTR)"amirfb: SetPanning: pan offsets x=%ld y=%ld "
                "unsupported (issue #64) -- full width is served regardless\n",
                (LONG)xoffset, (LONG)yoffset);

    /* Only trust an address our arena actually contains, whole-frame.
     * P96's allocator can legitimately fall back to system RAM when the
     * arena is full (seen live during Phase 1) -- system-RAM bitmaps are
     * freed on screen close and would leave the server reading a
     * dangling pointer; arena memory is allocated once in FindCard and
     * never freed, so even a stale in-arena base is always read-safe. */
    frame_bytes = (ULONG)AMIRFB_GEOMETRY_WIDTH(geom) *
                  AMIRFB_GEOMETRY_HEIGHT(geom) * AMIRFB_GEOMETRY_BPP(geom);
    if (!memory || memory < bi->MemoryBase ||
        memory + frame_bytes > bi->MemoryBase + bi->MemorySize) {
        KPrintF((CONST_STRPTR)"amirfb: SetPanning: bitmap %lx+%lx outside "
                "arena %lx+%lx -- not tracking it\n",
                (ULONG)memory, frame_bytes,
                (ULONG)bi->MemoryBase, (ULONG)bi->MemorySize);
        return;
    }

    g_amirfb_active_fb = memory;
}

/* Correctness-critical: the actual scan-out/render stride for a width in
 * our one format. Real logic, not a stub -- get this wrong and rendering
 * geometry breaks (docs/reference-rtg-gotchas.md #4).
 *
 * The height (d1) and ModeInfo (a1) parameters DO NOT EXIST before P96
 * 3.3.1 (iComp wiki version table): on the free 40.x baseline those
 * registers are just uninitialised caller state. That is the root cause
 * of what live testing (2026-07-26) observed before this was understood:
 * g_amirfb_active_width/height poisoned to nonsense (tens of thousands
 * of pixels) from a call here -- not a flaky ModeInfo, a parameter that
 * was never being passed at all. So the opportunistic geometry capture
 * from mi is version-gated (AMIRFB_RTG_VERSION_CBPR_HAS_MODEINFO above),
 * with the range check kept inside the gate as defence-in-depth for the
 * unverified pre-3.3.1 iComp window. Either way this is only a bonus
 * signal: the reliable "this mode is now active" source is
 * amirfb_capture_active_geometry (below, called from the render
 * vectors), which derives width from RenderInfo->BytesPerRow -- a value
 * every render op against our real framebuffer actually carries, on
 * every P96 version.
 *
 * CONFIRMED live (2026-07-26) against a real iComp P96 3.6.2 install
 * (rtg.library 43.x, Simon's own licence): d1/mi arrive correctly
 * populated (800x600, matching the real active mode) -- the exact
 * opposite of the free 40.x baseline's garbage/absent parameter. The
 * version gate above is doing real work, not just guarding against a
 * hypothetical: this is confirmed version drift, not merely suspected. */
static UWORD AmirfbCalculateBytesPerRow(struct BoardInfo *bi __asm("a0"),
                                        UWORD width __asm("d0"),
                                        UWORD height_331 __asm("d1"),
                                        struct ModeInfo *mi __asm("a1"),
                                        RGBFTYPE format __asm("d7"))
{
    (void)bi; (void)height_331;
    /* issue #11: unlike amirfb_capture_active_geometry (below), this
     * vector DOES receive the real format directly (d7) -- RGBFB_CLUT is
     * this board's only 1-byte/pixel format; anything else is R5G6B5.
     * That same knowledge feeds the bpp bit of the opportunistic
     * geometry capture here too, not just the return value. */
    if (g_amirfb_rtg_version >= AMIRFB_RTG_VERSION_CBPR_HAS_MODEINFO && mi) {
        /* issue #64 (per Simon: users can define any mode they want in
         * Picasso96Settings, so virtual/autoscroll desktops add nothing
         * this board needs -- disable rather than support them): a
         * displayable bitmap (mi != NULL) LARGER than its mode means P96
         * would need panning -- the documented contract ("return 0 if
         * the bitmap cannot be realised"; "if the ModeInfo dimensions
         * differ from d0/d1, panning will be needed and stricter limits
         * may apply") makes returning 0 the sanctioned refusal, failing
         * the oversized screen at open time. Off-screen bitmaps
         * (mi == NULL) are unaffected. Only possible on P96 3.3.1+/V44
         * cores, where mi/d1 exist at all -- the free 40.x baseline
         * can't distinguish the cases, so there SetPanning degrades
         * gracefully instead (adopts the bitmap width; see
         * AmirfbSetPanning). */
        if (width > mi->Width || height_331 > mi->Height) {
            KPrintF((CONST_STRPTR)"amirfb: CalculateBytesPerRow: refusing "
                    "oversized displayable bitmap %ldx%ld on %ldx%ld mode "
                    "(virtual desktop/autoscroll unsupported, issue #64)\n",
                    (LONG)width, (LONG)height_331,
                    (LONG)mi->Width, (LONG)mi->Height);
            return 0;
        }
        if (mi->Width > 0 && mi->Width <= AMIRFB_MAX_WIDTH &&
            mi->Height > 0 && mi->Height <= AMIRFB_MAX_HEIGHT) {
            g_amirfb_active_geometry =
                AMIRFB_PACK_GEOMETRY(mi->Width, mi->Height,
                                     format == RGBFB_CLUT ? 1 : 2);
        }
    }
    return (UWORD)(width * (format == RGBFB_CLUT ? 1 : AMIRFB_BYTESPERPIXEL));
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

/* issue #11: two formats now (R5G6B5, CLUT), but still no real hardware
 * mode-mixing constraint (BIB_NOMEMORYMODEMIX isn't set) -- this is a
 * plain software arena, any format's bytes coexist trivially in it, so
 * every format we support is always "compatible", regardless of which
 * one `format` asks about. */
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

/* Fallback only -- used when mi is NULL (no mode to derive a real value
 * from). AmirfbRegisterOneResolution's own PixelClock formula
 * (width*height*60) is the real, per-mode source of truth; this used to
 * ALSO be what ResolvePixelClock/GetPixelClock stamped into every mode's
 * ModeInfo regardless of its actual width/height (issue #51) -- stale
 * from before #29 added the second and third modes, and harmless only
 * because these vectors were themselves dead until #28's masquerade+
 * settings-attachment fix made the whole timing-vector group actually
 * fire live: every mode but 800x600 was getting the wrong pixel clock
 * reported the moment these vectors started running for real. */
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
        mi->PixelClock       = AMIRFB_MODE_PIXELCLOCK(mi->Width, mi->Height);
    }
    return 0;
}

static ULONG AmirfbGetPixelClock(struct BoardInfo *bi __asm("a0"),
                                 struct ModeInfo *mi __asm("a1"),
                                 ULONG index __asm("d0"),
                                 RGBFTYPE format __asm("d7"))
{
    (void)bi; (void)format;
    if (index != 0)
        return 0;
    return mi ? AMIRFB_MODE_PIXELCLOCK(mi->Width, mi->Height) : AMIRFB_NOMINAL_PIXELCLOCK;
}

/* No real PLL to load -- ResolvePixelClock already recorded the (fixed)
 * nominal clock in the ModeInfo. */
static void AmirfbSetClock(struct BoardInfo *bi __asm("a0"))
{
    (void)bi;
}

/* WARNING -- register-preservation contract (iComp P96 driver-development
 * docs, issue #39): SetMemoryMode/SetWriteMask/SetClearMask/SetReadPlane
 * are called inline in hot render paths and MUST preserve every CPU
 * register, not just the usual scratch set (d0/d1/a0/a1) an ordinary
 * vector call gets away with clobbering. These four are safe today only
 * because they are empty C functions that -O2 compiles down to a bare
 * `rts` touching no registers at all (confirmed for this exact toolchain/
 * flags via `m68k-amigaos-objdump -d build/amirfb_card.o`, 2026-07-26) --
 * that is incidental to the source being trivial, not something the
 * compiler is asked to guarantee. If any of these four ever needs a real
 * body (e.g. SetMemoryMode for a future banked/CLUT experiment), plain C
 * compilation is NOT enough to keep the contract: wrap it in hand-written
 * asm (movem.l save/restore of everything the C body touches) or
 * re-verify the generated code has zero register clobber before trusting
 * it inline. */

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

/* issue #33: frame-pacing lever, not a nuisance stub. BIF_VBLANKINTERRUPT
 * is not set (no real CRTC/vblank), and the BoardInfo spec's own wording
 * for that case is "delay the CPU on a best-effort basis" -- so instead
 * of returning immediately (the old behaviour, which let double-buffering
 * apps spin against a fictional 60Hz with no real throttle at all), this
 * blocks the caller until the RFB server task actually ships a real
 * FramebufferUpdate (g_amirfb_vsync_generation, rfb_server.h) or a bounded
 * timeout floor elapses -- so a client-less/idle board never stalls a
 * renderer indefinitely (e.g. no VNC client connected at all).
 *
 * Safe to call Delay() here (an ordinary blocking dos.library call, task
 * context only): unlike the render vectors (FillRect/BlitRect/etc, which
 * this driver's own docs/CLAUDE.md note can run "sometimes at interrupt
 * time" under Intuition/Layers locks), WaitVerticalSync exists precisely
 * so an application task can block waiting on a real hardware event --
 * the real reference driver's own implementation (P96CardDevelop's
 * CirrusGD5434.chip.asm) is a bounded busy-poll of a hardware status
 * register from ordinary task context, never interrupt time; no
 * responsible caller would invoke a "wait for vblank" primitive from
 * inside an interrupt handler, since that would stall the entire system.
 *
 * The real driver's `wait` (d0) parameter distinguishes waiting for the
 * start vs. the end of a hardware vblank pulse -- a distinction that has
 * no meaning here (we have no two-phase hardware signal to wait on
 * either side of), so it's ignored: every call just waits for the next
 * real update-or-timeout, regardless of `wait`'s value. */
#define AMIRFB_VSYNC_TIMEOUT_TICKS 25   /* ~500ms best-effort floor */

static void AmirfbWaitVerticalSync(struct BoardInfo *bi __asm("a0"),
                                   BOOL wait __asm("d0"))
{
    ULONG start_gen;
    LONG ticks_waited = 0;

    (void)bi; (void)wait;

    if (!DOSBase)
        return;

    start_gen = g_amirfb_vsync_generation;
    while (g_amirfb_vsync_generation == start_gen && ticks_waited < AMIRFB_VSYNC_TIMEOUT_TICKS) {
        Delay(1);
        ticks_waited++;
    }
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

/* issue #33 originally returned g_amirfb_vsync_generation's low bit here
 * -- REVERTED (issue #11 live debugging, 2026-08-11): confirmed at the
 * instruction level via Copperline's gdb stub that the P96 core busy-polls
 * this vector in a tight loop on the CALLER's task (seen live: the
 * Workbench task, pri 1, during a screen-mode switch -- jsr via
 * BoardInfo's GetVSyncState slot / tst.w d0 / branch back), and that
 * counter only ever advances when the RFB server task (pri 0) ships a
 * frame. Caller at higher priority spinning on a bit only a
 * lower-priority task can flip = a genuine priority-inversion livelock
 * ("AmiRFB Server" sat ready-but-never-scheduled in the exec task list
 * while Workbench span, machine-wide wedge). Intermittent by parity: only
 * wedged when the generation happened to be odd at switch time -- which
 * is why #33's own live test (timeout path, no switch) never caught it.
 *
 * Now: a value that self-progresses on every CALL, not on another task's
 * progress -- any "wait for vsync"/"wait while vsync" poll loop
 * terminates within two calls, from any context, with no cross-task
 * dependency. A shared non-atomic toggle is fine: any interleaving of
 * concurrent callers still progresses every caller's view. This drops
 * the "GetVSyncState mirrors real update cadence" nicety from #33 --
 * WaitVerticalSync (above) still provides the real pacing lever; this
 * vector's only hard requirement turns out to be "never let a poll loop
 * live-lock", which the counter's low bit violated by construction. */
static BOOL AmirfbGetVSyncState(struct BoardInfo *bi __asm("a0"),
                               BOOL unused __asm("d0"))
{
    static BOOL toggle;
    (void)bi; (void)unused;
    toggle = (BOOL)!toggle;
    return toggle;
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
                               RGBFTYPE format __asm("d0"))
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
 * here means recording enough about the op for the RFB server to know
 * where to look, and to send a same-surface blit as a CopyRect (see
 * docs/proposal.md). A fill's pixels are still checked in the shadow
 * buffer before anything is sent: something may have drawn over it since.
 *
 * Only pushes a dirty record when the op's RenderInfo->Memory is our one
 * visible framebuffer (bi->MemoryBase) -- Phase 1/2's single-screen
 * assumption. An op against some other (off-screen) bitmap on our board
 * still gets drawn correctly via *Default, just isn't reported as a
 * screen change: the safe direction to be wrong in is silently missing
 * an update to a buffer nobody's looking at, not corrupting the RFB
 * stream with content from it. */

/* Active-geometry capture, take 2 (issue #29). Live testing (2026-07-26)
 * showed BOTH SetGC (never fires at all) and AmirfbCalculateBytesPerRow
 * (sometimes never fires with a legitimate ModeInfo for an entire boot,
 * even though the board's real framebuffer geometry visibly changed --
 * confirmed by the resulting stride-mismatch corruption over RFB) are
 * unreliable "this mode is now active" signals. What every render op
 * against our board's real framebuffer DOES reliably carry is
 * ri->BytesPerRow -- the actual, current stride P96 is using right now,
 * already trusted for reads elsewhere in this driver. Since every entry
 * in g_modes[] has a distinct width by construction (issue #38 -- not
 * just a comment, an invariant this lookup depends on; issue #44 removed
 * the runtime registration loop that used to enforce it, so keep new
 * entries width-distinct by hand), width alone identifies which one is
 * active -- no externally-supplied
 * height needed, just a lookup in our own table. Called from every render
 * vector below (FillRect/BlitRect directly; the rest via
 * amirfb_push_generic_dirty) so whichever one fires first after a
 * switch updates it, typically within the very next screen repaint.
 *
 * bi->BitMapExtra (issue #19, real documented BoardInfo field, see
 * include/p96sdk/boardinfo.h) was investigated live as a possible
 * alternative height source for a future width-colliding-mode need
 * (FakeNativeModes): reliably NULL at every render vector call under
 * free P96 40.x (2026-07-26, verified across an icon click -- fires
 * AmirfbInvertRect, per issue #7 -- and several more clicks, never once
 * non-NULL). RE-TESTED (2026-07-26) against a real iComp P96 3.6.2
 * install (rtg.library 43.x, Simon's own licence) specifically to rule
 * out version drift as the cause (the same drift that DOES explain
 * CalculateBytesPerRow's ModeInfo, see above and issue #20) -- still
 * NULL. So this is NOT version drift: something else about how P96
 * populates BitMapExtra (likely tied to a bitmap-allocation model this
 * board's single fixed always-resident arena doesn't participate in,
 * unlike uaegfx's) rules it out on both cores tested. Ruled out as a
 * signal for this board's architecture; not retried here. */
static void amirfb_capture_active_geometry(struct BoardInfo *bi, struct RenderInfo *ri)
{
    ULONG geom;
    size_t i;

    /* issue #63: gate on the DISPLAYED screen's base (SetPanning-tracked),
     * not bi->MemoryBase -- with two screens open, the visible one's
     * bitmap is wherever P96's allocator put it, and only ops against IT
     * are screen changes worth reporting/inferring geometry from. */
    if (ri->Memory != (APTR)g_amirfb_active_fb || ri->BytesPerRow <= 0)
        return;

    /* issue #62: a real render op landed on our framebuffer -- the board
     * is no longer idle. Set here (after the "is this our board?" guard,
     * before the geometry-match early-return below) so it flips on the
     * very first draw regardless of whether geometry needs updating. */
    g_amirfb_board_active = 1;

    /* issue #58: DEMOTED to a fallback. AmirfbSetGC is now the primary
     * geometry/depth source (the ZZ9000 driver's pattern -- its SetGC
     * stores the received ModeInfo and nothing ever infers geometry from
     * render ops): "SetGC never fires" was only ever true before the
     * issue-#44 settings-file fix made the activation vector group live;
     * every mode switch AND the boot-time first activation demonstrably
     * call it now (probe traces, 2026-08-11, free 40.x baseline).
     *
     * If the current geometry's own stride already matches this render
     * op's real stride, whatever set it (SetGC, normally) stands --
     * critically, this is what lets several modes share a stride (the
     * five 640-wide-at-a-depth native-twin geometries, issue #58): a
     * stride match can't distinguish them, but it doesn't need to,
     * because SetGC already told us which one is active and nothing
     * about a matching stride contradicts that.
     *
     * Only when the stride genuinely disagrees with the current geometry
     * (SetGC missed an activation -- e.g. the pre-settings-file boot
     * window, or an rtg.library build that really doesn't call it) does
     * the table lookup below run, taking the FIRST stride match -- so
     * within any stride-sharing group, order g_modes[] with the most
     * likely fallback candidate (640x480, the classic) before the
     * exotics. */
    geom = g_amirfb_active_geometry;
    if ((UWORD)(AMIRFB_GEOMETRY_WIDTH(geom) * AMIRFB_GEOMETRY_BPP(geom))
        == ri->BytesPerRow)
        return;

    for (i = 0; i < AMIRFB_NUM_MODES; i++) {
        if ((UWORD)(g_modes[i].width * g_modes[i].bytesperpixel) == ri->BytesPerRow) {
            g_amirfb_active_geometry =
                AMIRFB_PACK_GEOMETRY(g_modes[i].width, g_modes[i].height,
                                     g_modes[i].bytesperpixel);
            return;
        }
    }
}

/* issue #30: polls the real Amiga pointer's current shape into the RFB
 * server's shared cursor state (AmirfbServerUpdateCursor, rfb_server.h).
 * No per-change callback exists for a soft-sprite board -- confirmed live
 * that AmirfbSetSprite always returns FALSE and SetSpritePosition/
 * SetSpriteImage/SetSpriteColor never fire even once across repeated
 * pointer moves -- so this is called opportunistically from the same
 * render-hook call sites amirfb_capture_active_geometry already is,
 * not from a real event.
 *
 * bi->MouseChunky is a per-pixel pen-index buffer (MouseWidth bytes/row,
 * MouseHeight rows; pen 0 == transparent, confirmed live) -- used only to
 * build the RFB Cursor validity mask, never sent itself.
 * bi->MouseImageBuffer is documented as "rendered to the destination
 * colour format" and confirmed live to already be native R5G6B5
 * (AMIRFB_BYTESPERPIXEL), MouseWidth*2 bytes/row -- read directly with no
 * conversion here (per-connection pixfmt conversion happens later, at
 * RFB send time, in rfb_server.c).
 *
 * issue #73: gated TWICE before any real work, because this runs inside
 * the Amiga's own rendering path (every FillRect/BlitRect/etc hook calls
 * it synchronously) and the old shape -- 192-byte memset + full per-pixel
 * mask/pixel rebuild + two memcmps, on EVERY hook call, just to usually
 * conclude "unchanged" -- taxed every single render op:
 *
 *   1. A rate gate: only every AMIRFB_CURSOR_POLL_EVERYth call proceeds
 *      at all (a shape change surfacing a few render ops late is
 *      invisible in practice -- pointer changes accompany bursts of
 *      redraws, and this polling was always opportunistic, not
 *      event-driven; there IS no per-change callback on a soft-sprite
 *      board, see above).
 *   2. A single-pass probe hash over the live MouseImageBuffer +
 *      MouseChunky (plus the dims/hotspot fields): one read pass, no
 *      writes, no staging copy -- a rotate-xor plus one multiply per
 *      buffer, weaker than tile_hash.c's hash but with little at stake
 *      (a colliding change just means the cursor updates on its NEXT
 *      change, never corruption). Only a probe mismatch pays for the
 *      full mask/pixel rebuild and the Disable()/Enable'd AmirfbServerUpdateCursor push.
 *
 * The probe hash replaces the old last_mask/last_pixels shadow copies and
 * their memcmps entirely (~3.3KB of BSS gone): the probe is a pure
 * function of exactly the bytes the rebuild reads, so probe-equal implies
 * content-equal (modulo the accepted collision case). The buffers are
 * live and unlocked, so a change landing between probe and rebuild can
 * store a pre-change hash against post-change content -- next gated poll
 * sees a mismatch and re-captures; self-healing, same staleness contract
 * as the tile-hash scan.
 *
 * `mask`/`pixels` are `static`, NOT stack locals, deliberately -- this is
 * called from deep within the render-hook call chain (Intuition's own
 * rendering already has frames on this stack), and the Amiga shell stack
 * is ~4KB total (CLAUDE.md); mask+pixels together are ~3.3KB
 * (AMIRFB_CURSOR_MASK_BYTES=192 + AMIRFB_CURSOR_MAX_PIXELS*sizeof(UWORD)
 * =3072), which silently overran the stack as locals -- confirmed live
 * (2026-08-11): AmirfbServerTask stopped accepting new connections and no
 * further render-hook activity was logged at all shortly after the first
 * few captures, consistent with corrupting whatever's adjacent on the
 * stack rather than a clean crash. Same rationale as hex_encode_tile's
 * own `static uint16_t snapshot[]` in rfb_encode.c. Not reentrant, but
 * this is single-threaded call-hook context, same as that precedent. */
#define AMIRFB_CURSOR_POLL_EVERY 16

static ULONG amirfb_probe_hash(const UBYTE *p, ULONG n, ULONG h)
{
    if (((ULONG)p & 3) == 0) {
        for (; n >= 4; n -= 4) {
            h = ((h << 5) | (h >> 27)) ^ *(const ULONG *)(const void *)p;
            p += 4;
        }
    }
    for (; n > 0; n--)
        h = ((h << 5) | (h >> 27)) ^ *p++;
    return h * 16777619UL;
}

static void amirfb_poll_cursor(struct BoardInfo *bi)
{
    static UWORD poll_gate;
    static ULONG last_probe;
    static UWORD last_width, last_height;
    static UBYTE last_hotspot_x, last_hotspot_y;
    static int have_last;

    static UBYTE mask[AMIRFB_CURSOR_MASK_BYTES];
    static UWORD pixels[AMIRFB_CURSOR_MAX_PIXELS];
    UWORD width, height;
    ULONG probe;
    size_t mask_row_bytes, row, col;

    if (++poll_gate < AMIRFB_CURSOR_POLL_EVERY)
        return;
    poll_gate = 0;

    width  = bi->MouseWidth;
    height = bi->MouseHeight;
    if (width == 0 || height == 0 ||
        width > AMIRFB_CURSOR_MAX_WIDTH || height > AMIRFB_CURSOR_MAX_HEIGHT ||
        bi->MouseChunky == NULL || bi->MouseImageBuffer == NULL)
        return;

    /* issue #11: on a CLUT screen the core renders bi->MouseImageBuffer in
     * the SCREEN's own format -- 1-byte pen indices, not the R5G6B5 pixels
     * the capture below assumes (SoftSpriteFlags now includes RGBFF_CLUT,
     * see InitCard) -- reading it as UWORDs would capture garbage. Skip
     * capture entirely on a CLUT screen: the client just keeps the last
     * 16-bit-mode cursor shape (or none, early boot), a documented scope
     * limitation of this increment rather than wrong colours. */
    if (AMIRFB_GEOMETRY_BPP(g_amirfb_active_geometry) == 1)
        return;

    probe = amirfb_probe_hash(bi->MouseImageBuffer,
                              (ULONG)width * height * AMIRFB_BYTESPERPIXEL,
                              2166136261u);
    probe = amirfb_probe_hash(bi->MouseChunky, (ULONG)width * height, probe);

    if (have_last && width == last_width && height == last_height &&
        bi->MouseXOffset == last_hotspot_x && bi->MouseYOffset == last_hotspot_y &&
        probe == last_probe)
        return;

    memset(mask, 0, sizeof(mask));
    mask_row_bytes = ((size_t)width + 7) / 8;
    for (row = 0; row < height; row++) {
        const UBYTE *chunky_row = bi->MouseChunky + row * width;
        const UWORD *pixel_row =
            (const UWORD *)(bi->MouseImageBuffer + row * (size_t)width * AMIRFB_BYTESPERPIXEL);
        UBYTE *mask_row = mask + row * mask_row_bytes;

        for (col = 0; col < width; col++) {
            pixels[row * width + col] = pixel_row[col];
            if (chunky_row[col] != 0)
                mask_row[col / 8] |= (UBYTE)(0x80 >> (col % 8));
        }
    }

    AmirfbServerUpdateCursor(width, height, (WORD)bi->MouseXOffset, (WORD)bi->MouseYOffset,
                             mask, pixels);

    last_width      = width;
    last_height     = height;
    last_hotspot_x  = bi->MouseXOffset;
    last_hotspot_y  = bi->MouseYOffset;
    last_probe      = probe;
    have_last = 1;
}

/* Clamps a rect to the currently-active screen bounds, in place --
 * returns FALSE if nothing of it survives (fully off-screen or already
 * empty), TRUE otherwise. Every dirty_rec pushed to the RFB server MUST
 * go through this: found live (2026-07-27, issue #28) that FillRect/
 * BlitRect used to push P96's raw WORD coordinates straight into a
 * dirty_rec's uint16_t fields completely unclamped, on the documented
 * (but apparently not always true) assumption that P96 core always
 * delivers already-clipped coordinates for those two vectors specifically
 * -- a negative x/y (plausible near screen edges during ordinary window
 * dragging/scrolling, nothing to do with a mode switch) wraps to a huge
 * uint16_t value on that cast, producing a dirty_rec describing a bogus
 * rect that overflows the RFB server's fixed-size Hextile strip buffer
 * when later re-encoded -- confirmed live as a client-reported stream
 * desync ("unknown message type"), the same class of symptom as the
 * separate Hextile-buffer-worst-case bug (see rfb_server.c's
 * AMIRFB_HEXTILE_TILE_WORST_CASE). Clamping here costs nothing when the
 * input already was in-bounds (a no-op), so there's no reason for any
 * dirty_rec producer to skip it, whatever P96 core is assumed to
 * guarantee elsewhere. */
static BOOL amirfb_clamp_to_screen(WORD *x, WORD *y, WORD *w, WORD *h)
{
    ULONG geom = g_amirfb_active_geometry;
    UWORD active_w = AMIRFB_GEOMETRY_WIDTH(geom);
    UWORD active_h = AMIRFB_GEOMETRY_HEIGHT(geom);

    if (*x < 0) { *w += *x; *x = 0; }
    if (*y < 0) { *h += *y; *y = 0; }
    if (*w <= 0 || *h <= 0 || *x >= active_w || *y >= active_h)
        return FALSE;
    if (*x + *w > active_w) *w = (WORD)(active_w - *x);
    if (*y + *h > active_h) *h = (WORD)(active_h - *y);
    return TRUE;
}

static void AmirfbFillRect(struct BoardInfo *bi __asm("a0"),
                          struct RenderInfo *ri __asm("a1"),
                          WORD x __asm("d0"), WORD y __asm("d1"),
                          WORD w __asm("d2"), WORD h __asm("d3"),
                          ULONG color __asm("d4"), UBYTE mask __asm("d5"),
                          RGBFTYPE format __asm("d7"))
{
    bi->FillRectDefault(bi, ri, x, y, w, h, color, mask, format);
    amirfb_capture_active_geometry(bi, ri);
    amirfb_poll_cursor(bi);

    if (ri->Memory == (APTR)g_amirfb_active_fb && amirfb_clamp_to_screen(&x, &y, &w, &h)) {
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

/* Register args per boardinfo.h (d0,d1=srcx,srcy; d2,d3=dstx,dsty; d4,d5=w,h;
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
    amirfb_capture_active_geometry(bi, ri);
    amirfb_poll_cursor(bi);

    if (ri->Memory == (APTR)g_amirfb_active_fb) {
        /* Clamp the destination rect against the screen (same rationale
         * as amirfb_clamp_to_screen's own comment), then carry whatever
         * got trimmed off dstx/dsty's left/top edges over to srcx/srcy
         * too -- a rigid 1:1 copy, so if the destination's origin moved
         * right/down by N to land on-screen, the source's origin must
         * move by the same N to stay aligned with it. */
        WORD orig_dstx = dstx, orig_dsty = dsty;

        if (amirfb_clamp_to_screen(&dstx, &dsty, &w, &h)) {
            dirty_rec rec;
            ULONG geom = g_amirfb_active_geometry;
            UWORD active_w = AMIRFB_GEOMETRY_WIDTH(geom);
            UWORD active_h = AMIRFB_GEOMETRY_HEIGHT(geom);
            BOOL src_ok;

            srcx = (WORD)(srcx + (dstx - orig_dstx));
            srcy = (WORD)(srcy + (dsty - orig_dsty));
            /* Unlike the destination, the source can't be trimmed and
             * stay a valid 1:1 copy -- if it doesn't fit, this specific
             * optimisation (re-encode via CopyRect, referencing pixels
             * already at src rather than reading them) isn't safe to use
             * at all (found in an independent review, issue #28: P96
             * delivers unclipped coordinates to this vector, same as the
             * destination fix above -- a negative or out-of-range srcx/
             * srcy wraps to a huge uint16_t on the cast below). Fall back
             * to DIRTY_OP_GENERIC for the (already-clamped, valid)
             * destination rect instead -- the consumer re-encodes it
             * straight from the shadow buffer with no dependency on src
             * at all, exactly the same fallback already used when a
             * client doesn't support CopyRect. */
            src_ok = srcx >= 0 && srcy >= 0 &&
                     (UWORD)srcx + w <= active_w && (UWORD)srcy + h <= active_h;

            memset(&rec, 0, sizeof(rec));
            rec.op    = src_ok ? DIRTY_OP_COPYRECT : DIRTY_OP_GENERIC;
            rec.x     = (uint16_t)dstx;
            rec.y     = (uint16_t)dsty;
            rec.w     = (uint16_t)w;
            rec.h     = (uint16_t)h;
            rec.src_x = src_ok ? (uint16_t)srcx : 0;
            rec.src_y = src_ok ? (uint16_t)srcy : 0;
            AmirfbServerPushDirty(&rec);
        }
    }
}

/* Clamps a rect to the currently-active screen bounds, in place --
 * returns FALSE if nothing of it survives (fully off-screen or already
 * empty), TRUE otherwise. Every dirty_rec pushed to the RFB server MUST
 * go through this: found live (2026-07-27, issue #28) that FillRect/
 * BlitRect used to push P96's raw WORD coordinates straight into a
 * dirty_rec's uint16_t fields completely unclamped, on the documented
 * (but apparently not always true) assumption that P96 core always
 * delivers already-clipped coordinates for those two vectors specifically
 * -- a negative x/y (plausible near screen edges during ordinary window
 * dragging/scrolling, nothing to do with a mode switch) wraps to a huge
 * uint16_t value on that cast, producing a dirty_rec describing a bogus
 * rect that overflows the RFB server's fixed-size Hextile strip buffer
 * when later re-encoded -- confirmed live as a client-reported stream
 * desync ("unknown message type"), the same class of symptom as the
 * separate Hextile-buffer-worst-case bug (see rfb_server.c's
 * AMIRFB_HEXTILE_TILE_WORST_CASE). Clamping here costs nothing when the
 * input already was in-bounds (a no-op), so there's no reason for any
 * dirty_rec producer to skip it, whatever P96 core is assumed to
 * guarantee elsewhere. */
/* Shared by the render vectors below that have no compact synthesis
 * target (InvertRect/BlitTemplate/BlitPattern carry an exact rect but no
 * single colour/source to encode from; DrawLine doesn't even carry a
 * rect, see AmirfbDrawLine) -- pushes a plain DIRTY_OP_GENERIC record, so
 * the RFB server knows to re-encode that area from the shadow buffer
 * rather than leaving it stale. */
static void amirfb_push_generic_dirty(struct BoardInfo *bi, struct RenderInfo *ri,
                                      WORD x, WORD y, WORD w, WORD h)
{
    dirty_rec rec;

    amirfb_capture_active_geometry(bi, ri);
    amirfb_poll_cursor(bi);

    if (ri->Memory != (APTR)g_amirfb_active_fb)
        return;

    if (!amirfb_clamp_to_screen(&x, &y, &w, &h))
        return;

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

/* issue #76 (replacing the original deliberately-generous
 * (2*Length+1)^2 square, which re-encoded ~160K pixels for a 200px
 * diagonal): struct Line's segment geometry is documented well enough
 * to bound the dirty rect directionally without replicating Bresenham
 * (p96-driver-development skill, functions-blitter.md): (X,Y) is the
 * SEGMENT start, Length is the segment's extent in pixels along the
 * MAJOR axis, Horizontal says which axis that is, and lDelta/sDelta
 * are the whole line's major/minor deltas WITH SIGN -- so the segment
 * extends Length pixels from the start toward sign(lDelta) along the
 * major axis, and toward sign(sDelta) along the minor axis by at most
 * |sDelta|*Length/|lDelta| pixels plus Bresenham rounding. The +2
 * slack covers that rounding (the per-step minor position is within
 * +-1 of the exact slope line, plus the inclusive start pixel); minor
 * extent can also never exceed the major extent (|sDelta| <= |lDelta|
 * by construction), which doubles as the |lDelta|==0 degenerate-case
 * bound. Still a superset, just a directional slope-shaped one: a
 * near-horizontal window border now dirties Length x ~3 instead of
 * (2*Length+1)^2, and amirfb_clamp_to_screen still handles any
 * off-screen overhang. */
static void AmirfbDrawLine(struct BoardInfo *bi __asm("a0"),
                          struct RenderInfo *ri __asm("a1"),
                          struct Line *line __asm("a2"),
                          UBYTE mask __asm("d0"), RGBFTYPE format __asm("d7"))
{
    WORD len, labs, sabs, minor_span;
    WORD x0, y0, w, h;

    bi->DrawLineDefault(bi, ri, line, mask, format);

    len = (WORD)line->Length;
    if (len < 1)
        len = 1;

    labs = (WORD)(line->lDelta < 0 ? -line->lDelta : line->lDelta);
    sabs = (WORD)(line->sDelta < 0 ? -line->sDelta : line->sDelta);

    if (labs > 0)
        minor_span = (WORD)(((LONG)sabs * len) / labs + 2);
    else
        minor_span = len;
    if (minor_span > len)
        minor_span = len;

    if (line->Horizontal) {
        x0 = (WORD)(line->lDelta < 0 ? line->X - (len - 1) : line->X);
        y0 = (WORD)(line->sDelta < 0 ? line->Y - (minor_span - 1) : line->Y);
        w = len;
        h = minor_span;
    } else {
        y0 = (WORD)(line->lDelta < 0 ? line->Y - (len - 1) : line->Y);
        x0 = (WORD)(line->sDelta < 0 ? line->X - (minor_span - 1) : line->X);
        w = minor_span;
        h = len;
    }
    amirfb_push_generic_dirty(bi, ri, x0, y0, w, h);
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

/* "PORT=" prefix match + decimal parse (issue #66) -- same self-contained
 * scan discipline as amirfb_parse_password_tooltype above (no strncmp/
 * atoi under -nostdlib). Leaves g_amirfb_rfb_port at
 * AMIRFB_RFB_PORT_DEFAULT if the tooltype is absent, empty, contains a
 * non-digit, or parses to 0 or >65535 (not a valid TCP port) -- a
 * malformed override should fall back to the real default, never to a
 * silently-wrong port number. */
static void amirfb_parse_port_tooltype(STRPTR *toolTypes)
{
    static const char prefix[] = "PORT=";
    int i;

    g_amirfb_rfb_port = AMIRFB_RFB_PORT_DEFAULT;
    if (!toolTypes)
        return;

    for (i = 0; toolTypes[i]; i++) {
        STRPTR tt = toolTypes[i];
        int j;
        ULONG value = 0;
        int digits = 0;

        for (j = 0; prefix[j]; j++) {
            if (tt[j] != prefix[j])
                break;
        }
        if (prefix[j] != '\0')
            continue;   /* this tooltype doesn't start with PORT= */

        for (; tt[j]; j++) {
            if (tt[j] < '0' || tt[j] > '9' || value > 65535)
                return;   /* non-digit or overflow -- leave the real default */
            value = value * 10 + (ULONG)(tt[j] - '0');
            digits++;
        }
        if (digits == 0 || value == 0 || value > 65535)
            return;
        g_amirfb_rfb_port = (UWORD)value;
        return;
    }
}

/* MAXMEM=<KB> ToolType (issue #105): overrides the arena size FindCard
 * chose from ENV:AmiRFB/MAXMEM or the default. FindCard can't read it
 * itself (see the comment there), so replace its arena here. Safe because
 * rtg.library (40.3945 and 43.760, by disassembly) only reads
 * bi->MemoryBase/MemorySize after InitCard returns -- so this must run
 * before InitCard itself uses either field. Absent or malformed values
 * leave FindCard's arena alone. Returns FALSE only if no arena could be
 * allocated at all. */
static BOOL amirfb_apply_maxmem_tooltype(struct BoardInfo *bi,
                                         STRPTR *toolTypes)
{
    static const char prefix[] = "MAXMEM=";
    ULONG old_size = bi->MemorySize;
    ULONG size, kb = 0;
    APTR arena;
    int i;

    if (!toolTypes)
        return TRUE;

    for (i = 0; toolTypes[i]; i++) {
        STRPTR tt = toolTypes[i];
        int j;

        for (j = 0; prefix[j]; j++) {
            if (tt[j] != prefix[j])
                break;
        }
        if (prefix[j] == '\0') {
            kb = amirfb_parse_kb((const char *)tt + j);
            break;
        }
    }
    if (kb == 0)
        return TRUE;

    size = amirfb_arena_size_from_kb(kb);
    if (size == old_size)
        return TRUE;

    /* Free first: the old and new arenas may not fit side by side. */
    FreeMem(bi->MemoryBase, old_size);
    arena = AllocMem(size, MEMF_FAST | MEMF_CLEAR);
    if (!arena) {
        KPrintF((CONST_STRPTR)"amirfb: InitCard: MAXMEM AllocMem(%ld) failed, "
                "keeping %ld\n", (LONG)size, (LONG)old_size);
        size = old_size;
        arena = AllocMem(size, MEMF_FAST | MEMF_CLEAR);
    }
    bi->MemoryBase   = (UBYTE *)arena;
    bi->MemoryIOBase = (UBYTE *)arena;
    bi->MemorySize   = arena ? size : 0;
    return arena != NULL;
}

/* ---- InitCard ------------------------------------------------------------
 * a1 = ToolTypes: a NULL-terminated STRPTR array (icon do_ToolTypes format;
 * confirmed against PiccoloSD64.card.asm's DACHACK scan loop). PASSWORD
 * (issue #14), PORT (issue #66) and MAXMEM (issue #105) are read here.
 */
static BOOL InitCard(struct BoardInfo *bi __asm("a0"),
                     STRPTR *toolTypes __asm("a1"),
                     struct CardBase *base __asm("a6"))
{
    int i;

    amirfb_parse_password_tooltype(toolTypes);
    amirfb_parse_port_tooltype(toolTypes);

    (void)base;

    KPrintF((CONST_STRPTR)"amirfb: InitCard entry\n");

    if (!amirfb_apply_maxmem_tooltype(bi, toolTypes))
        return FALSE;
    KPrintF((CONST_STRPTR)"amirfb: InitCard: arena %ld KB\n",
            (LONG)(bi->MemorySize / 1024));

    /* rtg.library is our caller, so it's guaranteed to be on the Exec
     * library list right now -- FindName under Forbid rather than
     * OpenLibrary (nothing to hold open: we only want lib_Version, and
     * the core can't be expunged out from under a driver it's mid-way
     * through initialising). */
    Forbid();
    {
        struct Library *rtg =
            (struct Library *)FindName(&SysBase->LibList, (STRPTR)"rtg.library");
        if (rtg)
            g_amirfb_rtg_version = rtg->lib_Version;
    }
    Permit();
    KPrintF((CONST_STRPTR)"amirfb: InitCard: rtg.library version %ld\n",
            (LONG)g_amirfb_rtg_version);

    bi->BoardName             = (char *)LibName;
    /* Masquerading as BT_uaegfx, not BT_Prototype7 (the SDK's own
     * placeholder for "no assigned BTYPE yet") -- deliberate, not a
     * throwaway test artifact. Confirmed live (issue #28): a card
     * registered under an unrecognised BoardType can never get a
     * Devs:Picasso96Settings file attached to it (AttachSettings/
     * Picasso96Mode both gate on a hardcoded BoardType-name whitelist),
     * and without a settings-attached mode the entire mode-timing/
     * display-activation vector group (SetGC/SetPanning/ResolvePixelClock/
     * GetPixelClock/SetClock) never fires at all -- confirmed dead under
     * BT_Prototype7 on both the free P96 40.x baseline and a real iComp
     * P96 3.6.2 install. BT_uaegfx is on that whitelist and is the
     * masquerade Emu68's VideoCore.card itself uses (precedent, not
     * guesswork). Issue #43 tracks requesting a real, permanently
     * assigned BTYPE from iComp for the commercial v3.x line -- but even
     * once that lands, the free/frozen v2.x baseline (rtg.library ~40.x,
     * no path to a future update) will likely still need this masquerade
     * indefinitely, so don't assume getting #43 makes this line go away. */
    bi->BoardType             = BT_uaegfx;
    /* PCT_S3ViRGE/GCT_S3ViRGE, not *_Unknown -- matching Emu68's
     * VideoCore.card, which pairs its own BT_uaegfx masquerade with these
     * same two fields (issue #47). uaegfx is a fully virtual board with no
     * real RAMDAC/chip of its own, so there's no more "authentic" choice
     * here than Emu68's; this just avoids being an unexamined
     * inconsistency (a board otherwise claiming to be uaegfx-compatible
     * reporting no chip/DAC at all) and matches what P96CheckBoards shows
     * for a real board. Reviewed against a disassembly-verified account
     * of rtg.library 43.760's BoardType-reading call sites
     * (p96-driver-development skill, boardinfo-fields.md): none of the
     * seven sites read PaletteChipType/GraphicsControllerType, only
     * BoardType itself (settings-association logic, plus two BT_Altais/
     * BT_CVisionPPC-specific workaround branches) -- no evidence either
     * field gates anything for us. This change is cosmetic/precedent-
     * matching, not fixing a discovered functional gap. */
    bi->PaletteChipType       = PCT_S3ViRGE;
    bi->GraphicsControllerType = GCT_S3ViRGE;
    bi->BitsPerCannon         = 8;
    bi->Flags                 = 0;   /* no hardware sprite/interrupt/blitter */
    /* MoniSwitch left at 0 reads as "not set" per P96CheckBoards, and
     * ModeNotAvailable() flags our placeholder mode unavailable (reason
     * 0x2000, undocumented in the NDK's DI_AVAIL_* bits). Experiment:
     * a nonzero placeholder in case an unset switch is read as
     * "no monitor attached". See docs/p1.2-mode-registration-findings.md. */
    bi->MoniSwitch            = 1;
    /* issue #11: must cover EVERY format the board can open a screen in,
     * not just R5G6B5 -- found live: with this left R5G6B5-only while
     * RGBFormats advertised CLUT, a ScreenMode "Use" of the 8-bit mode
     * silently re-opened the previous 16-bit mode instead (P96 core
     * treats a soft-sprite board's screen format as unusable when the
     * soft sprite can't be rendered in it -- no error, just a fallback).
     * Consequence for issue #30's cursor capture: on a CLUT screen the
     * core renders bi->MouseImageBuffer in the SCREEN's format (1
     * byte/pixel pen index), not R5G6B5 -- amirfb_poll_cursor handles
     * that by skipping capture on CLUT screens (see its own comment). */
    bi->SoftSpriteFlags       = RGBFF_R5G6B5 | RGBFF_CLUT;
    bi->ChipFlags             = 0;
    bi->CardFlags             = 0;
    bi->RGBFormats            = RGBFF_R5G6B5 | RGBFF_CLUT;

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
     * we have no real CRTC. The capability ceiling itself is the largest
     * of g_modes (issue #29, AMIRFB_MAX_WIDTH/HEIGHT in amirfb_card.h),
     * not any one specific mode. */
    bi->MaxHorValue[HICOLOR]      = AMIRFB_MAX_WIDTH + 40;
    bi->MaxVerValue[HICOLOR]      = AMIRFB_MAX_HEIGHT + 28;
    bi->MaxHorResolution[HICOLOR] = AMIRFB_MAX_WIDTH;
    bi->MaxVerResolution[HICOLOR] = AMIRFB_MAX_HEIGHT;
    bi->PixelClockCount[HICOLOR]  = 1;

    /* issue #11: CHUNKY (settings.h's enum name for the 8-bit CLUT depth
     * class -- confirmed live: left zeroed by the loop above, P96 core
     * enumerated zero CLUT modes in ScreenMode Prefs at all, even though
     * tools/make_settings.py's shipped Devs:Picasso96Settings correctly
     * contained the RSHD/MIHD pair for it -- this ceiling being 0x0 reads
     * as "this board supports no resolution whatsoever at this depth",
     * filtering the mode out before the settings file is even consulted.
     * Same +40/+28 nominal blanking-overhead reasoning as HICOLOR above;
     * same ceiling too, now that every resolution exists at both depths
     * (issue #11 follow-up). */
    bi->MaxHorValue[CHUNKY]      = AMIRFB_MAX_WIDTH + 40;
    bi->MaxVerValue[CHUNKY]      = AMIRFB_MAX_HEIGHT + 28;
    bi->MaxHorResolution[CHUNKY] = AMIRFB_MAX_WIDTH;
    bi->MaxVerResolution[CHUNKY] = AMIRFB_MAX_HEIGHT;
    bi->PixelClockCount[CHUNKY]  = 1;

    /* Left unset, these default to 4096x4096 (p96-driver-development
     * skill, "Memory fields easy to under-specify") -- confirmed live
     * (issue #45/#48): Picasso96Mode's "create all the modes" toolbar
     * button generates modes up to whatever this ceiling allows, and an
     * unbounded 4096x4096 produced a Picasso96Settings file so large it
     * correlated with serious guest boot/responsiveness problems. Bound
     * to what g_modes/AMIRFB_MAX_WIDTH/HEIGHT can actually hold, same
     * ceiling as MaxHorResolution/MaxVerResolution just above, so
     * tooling can't generate a mode we don't actually support. */
    bi->MaxBMWidth  = AMIRFB_MAX_WIDTH;
    bi->MaxBMHeight = AMIRFB_MAX_HEIGHT;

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

    /* No bi->ResolutionsList registration here (issue #44 -- see the
     * "Resolution table" comment above): a shipped Devs:Picasso96Settings
     * (tools/make_settings.py) is what actually provides a usable,
     * activation-capable mode now, and that's the installer's job, not
     * InitCard's. Without one, the board initialises and still serves its
     * default RFB geometry, but only the core's own auto-placeholder mode
     * is enumerable in ModeList/p96AllocModeListTags. */

    /* P1.3: spawn the RFB server process (docs/proposal.md "Execution
     * model" -- card hooks/InitCard never touch the network themselves;
     * everything from here on runs in this separate process). A failed
     * spawn degrades the same way a failed resolution registration does:
     * the board still exists, it just has nothing serving it. */
    if (!DOSBase)
        DOSBase = (struct DosLibrary *)OpenLibrary((STRPTR)"dos.library", 37);
    if (DOSBase) {
        struct Process *server;

        AmirfbServerSetFramebuffer(bi->MemoryBase, bi->MemorySize);
        /* issue #63: the displayed-screen base starts at the arena base
         * (what the splash-era zeroed content lives at) until the first
         * SetPanning reports a real screen's bitmap address. */
        g_amirfb_active_fb = bi->MemoryBase;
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

/* issue #34 (observation 7): expunge/teardown ordering. Standard AUTOINIT
 * boilerplate -- frees the library's own code/data segment once
 * lib_OpenCnt reaches zero, deferred via LIBF_DELEXP while still open.
 *
 * Dormant in practice: rtg.library never expunges a running .card, and
 * once InitCard has spawned the RFB server process, that process's own
 * OpenLibrary() call in AmirfbServerTask (rfb_server.c) pins lib_OpenCnt
 * above zero for the process's entire (never-exiting) lifetime regardless
 * -- so the free path below can only run before that pin exists (i.e.
 * before/during a FindCard+InitCard pair that hasn't reached the server
 * spawn yet), which is a narrow, ordinary "board never got initialised"
 * teardown, not a "server keeps running on freed code" hazard. The
 * FindCard arena is intentionally NOT freed here or anywhere else (see
 * FindCard's own comment) -- this function's job is only the library's
 * code/data segment, never the board's memory. */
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

/* "used": nothing references the ROMTag except itself (exec finds it by
 * scanning the hunk), so GCC 16 discards it at -O2 -- and with it every
 * static function only it reaches, leaving a card that links cleanly but
 * can never load. */
static const struct Resident ROMTag __attribute__((used)) = {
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
