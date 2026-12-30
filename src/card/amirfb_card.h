/*
 * amirfb_card.h -- geometry shared between the card driver and the RFB
 * server task.
 *
 * Multiple resolutions (issue #29): the board now registers more than one
 * LibResolution/ModeInfo (see g_modes in amirfb_card.c), all at this one
 * fixed depth -- colour-depth changes (8-bit CLUT, issue #11) are a
 * separate, later increment, not this one. AMIRFB_DEFAULT_WIDTH/HEIGHT is
 * just the fallback g_amirfb_active_geometry starts out packed as, before
 * the card hooks have ever captured which mode the core actually
 * activated (matches g_modes[0], today's original 800x600 mode) -- it
 * does NOT mean "the only mode" any more. MAXMEM/MAXDEPTH-driven mode
 * *list* generation is still Phase 3, issue #12.
 */
#ifndef AMIRFB_CARD_H
#define AMIRFB_CARD_H

#define AMIRFB_DEFAULT_WIDTH     800
#define AMIRFB_DEFAULT_HEIGHT    600

/* R5G6B5's bytesperpixel -- since issue #11 (8-bit CLUT) this is NOT the
 * only format any more (a CLUT mode is 1 byte/pixel), so this constant
 * is now only correct for (a) the R5G6B5 default before any hook has
 * captured a real active mode, and (b) the arena-size worst-case
 * assertion below (2 bytes/pixel is still the largest of the two).
 * Everywhere a stride/size genuinely depends on the CURRENTLY ACTIVE
 * mode must read AMIRFB_GEOMETRY_BPP from the same packed
 * g_amirfb_active_geometry word it read width/height from (below) --
 * every resolution now exists at BOTH depths, so bytesperpixel is not
 * derivable from geometry dimensions at all any more. */
#define AMIRFB_BYTESPERPIXEL     2

/* The largest width/height across g_modes (amirfb_card.c) -- must be kept
 * in sync with that table by hand (update both together), since these
 * need to be compile-time constants: InitCard's MaxHorResolution/
 * MaxVerResolution capability-ceiling fields and, more importantly, the
 * RFB server's static tile-hash array (g_tile_hashes in rfb_server.c)
 * both need a fixed upper bound, not something computed from a runtime
 * loop over the mode table. */
#define AMIRFB_MAX_WIDTH  1280
#define AMIRFB_MAX_HEIGHT 768

/* The currently-active mode's geometry, per amirfb_capture_active_geometry's
 * capture (see its own comment in amirfb_card.c -- AmirfbSetGC never
 * actually fires in practice). Read by both the card hooks (dirty-rect
 * clamping) and the RFB server task (ServerInit dimensions, shadow-buffer
 * stride, tile-hash geometry) -- same resident data segment, no IPC
 * needed, same pattern as g_amirfb_password below.
 *
 * Packed as one ULONG (width in the high UWORD, height in the low UWORD)
 * -- NOT two separate UWORDs -- so that updating both together is a
 * single aligned 32-bit store, atomic with respect to interrupts and
 * other tasks on 68k (an instruction can't be interrupted mid-execution).
 * This matters because the card hooks that update this run "sometimes
 * interrupt time" (see CLAUDE.md's architecture notes) where Forbid()/
 * Permit() would be illegal to call -- two separate UWORD stores here
 * previously let a reader on the separate RFB server task observe a torn
 * pair (old width with new height, or vice versa) describing a
 * combination that matches no real registered mode, which a Hextile
 * re-encode against that bogus geometry then reported client-side as
 * "Hextile out of bounds" (issue #28) -- intermittently, since it only
 * manifests if a reader's two-word read lands in the exact gap between
 * the writer's two stores. ALWAYS go through
 * AMIRFB_PACK_GEOMETRY/AMIRFB_GEOMETRY_WIDTH/AMIRFB_GEOMETRY_HEIGHT/
 * AMIRFB_GEOMETRY_BPP -- reading the fields as separate expressions
 * (even back to back) reintroduces exactly this bug. Defined in
 * amirfb_card.c.
 *
 * issue #11 follow-up (every resolution at both depths): the active
 * mode's bytesperpixel now ALSO lives in this same packed word -- bit 15
 * of the height halfword (set == 1-byte CLUT, clear == 2-byte R5G6B5).
 * It can't be derived from (width, height) any more, since the same
 * resolution exists at both depths, and it has to change atomically WITH
 * the geometry for exactly the same torn-read reason as width/height
 * themselves (a reader pairing a new width with a stale bpp would compute
 * a bogus stride). Heights max out at AMIRFB_MAX_HEIGHT (768), well
 * under the 15 bits this leaves them. */
extern ULONG g_amirfb_active_geometry;

/* issue #62: 0 until the board is first drawn to since load; the RFB
 * server shows the idle "no Amiga screen active" splash while it's 0.
 * Set by SetGC and the render hooks, read by the server task -- same
 * resident-global pattern as g_amirfb_active_geometry. Defined in
 * amirfb_card.c. */
extern UWORD g_amirfb_board_active;

/* issue #63: the currently-DISPLAYED screen's framebuffer base inside the
 * arena -- published by AmirfbSetPanning on every screen activation (the
 * only vector that carries the bitmap address), initialized to
 * bi->MemoryBase in InitCard. The render hooks gate dirty-tracking on it
 * (an op against a background screen's bitmap isn't visible and must not
 * be reported), and the RFB server snapshots it per connection alongside
 * the packed geometry. Single aligned 32-bit store/load == atomic on
 * 68020+; the transient (new-geometry, old-base) window during one
 * activation sequence is handled by the server's consumer-side bounds
 * clamp + full-frame-on-change, see rfb_server.c. Defined in
 * amirfb_card.c. */
extern UBYTE * volatile g_amirfb_active_fb;

#define AMIRFB_GEOMETRY_CLUT_BIT 0x8000u

#define AMIRFB_PACK_GEOMETRY(w, h, bpp) \
    (((ULONG)(UWORD)(w) << 16) | (ULONG)(UWORD)(h) | \
     ((bpp) == 1 ? (ULONG)AMIRFB_GEOMETRY_CLUT_BIT : 0))
#define AMIRFB_GEOMETRY_WIDTH(g)  ((UWORD)((g) >> 16))
#define AMIRFB_GEOMETRY_HEIGHT(g) ((UWORD)((g) & 0x7FFFu))
#define AMIRFB_GEOMETRY_BPP(g)    (((g) & AMIRFB_GEOMETRY_CLUT_BIT) ? 1 : 2)

/* Total VRAM declared to P96 (bi->MemorySize) -- deliberately larger than
 * even the largest registered mode's exact framebuffer (1024x768x2 =
 * 1,572,864 bytes -- see g_modes in amirfb_card.c). An arena sized with
 * zero slack left P96's bitmap allocator no room for its own bookkeeping,
 * so it silently fell back to allocating screen bitmaps from system RAM
 * instead of our board (p96GetBitMapAttr(P96BMA_ISONBOARD) read 0) -- see
 * docs/p1.4-workbench-on-board.md.
 *
 * Budget-driven arena sizing (issue #12): FindCard reads ENV:AmiRFB/MAXMEM
 * (whole KB, GetVar/GVF_GLOBAL_ONLY -- same ENV:/ENVARC: convention as
 * ~/src/amiauth/src/amiga/prefs.c) and uses that as bi->MemorySize instead
 * of a fixed constant, clamped to [AMIRFB_ARENA_MIN_SIZE,
 * AMIRFB_ARENA_MAX_SIZE]. Unconfigured default: 1/4 of the largest free
 * fast-RAM block (AvailMem(MEMF_FAST|MEMF_LARGEST)), same clamp. No prefs
 * editor exists yet to set this graphically (Phase 4, issue #18) -- for
 * now, `Echo <KB> >ENVARC:AmiRFB/MAXMEM` (a plain one-line text file,
 * confirmed live: FindCard's GetVar(GVF_GLOBAL_ONLY) reads it correctly
 * even though it runs before Startup-Sequence's own `Assign ENV: RAM:ENV`
 * -- ENVARC: itself is already a live assign that early, independent of
 * that later ENV:/RAM:ENV wiring) from the Shell, taking effect on the
 * next boot -- FindCard runs long before anything could hot-apply a
 * change. A valid MAXMEM= ToolType on the monitor icon (issue #105, same
 * units and clamp) takes precedence; it is applied in InitCard, because
 * FindCard isn't given ToolTypes on free P96. MAXDEPTH (also issue #12's original
 * scope) is NOT implemented: this driver has exactly one depth (R5G6B5)
 * today, so there is nothing yet for a depth cap to filter -- blocked on
 * #11 (8-bit CLUT) or a 24/32-bit increment existing first. */
#define AMIRFB_ARENA_MIN_SIZE ((ULONG)2 * 1024 * 1024)   /* today's old fixed size */
#define AMIRFB_ARENA_MAX_SIZE ((ULONG)32 * 1024 * 1024)  /* generous, not a real limit */
#define AMIRFB_ARENA_DEFAULT_FRACTION 4                  /* 1/4 of largest free block */

/* issue #34: compile-time guarantee that the arena floor can always fit
 * the largest registered mode's exact framebuffer (AMIRFB_MAX_WIDTH/
 * HEIGHT above, kept in sync with g_modes by hand). Without this tie, a
 * future increment that grows AMIRFB_MAX_WIDTH/HEIGHT (a new, bigger mode)
 * without also raising this floor would silently reintroduce a real bug
 * found live investigating #34: with an arena smaller than the largest
 * mode, P96 never actually places a bitmap at bi->MemoryBase (confirmed
 * live: no render hook fires at all, ri->Memory never matches, so
 * g_amirfb_active_geometry never advances off its compile-time default)
 * -- but the RFB server still reads that many bytes from g_framebuffer
 * regardless of whether anything real is there, straight past the end of
 * the real AllocMem() block FindCard reserved and into whatever's
 * adjacent in the fast-RAM heap, leaking arbitrary guest memory over the
 * wire as bogus "framebuffer content" (reproduced live with an
 * artificially shrunk AMIRFB_ARENA_MIN_SIZE). The relationship already
 * holds today (2MB vs 1024x768x2=1,572,864) -- this just makes it a build
 * failure instead of a silent landmine if it's ever violated. Classic
 * negative-array-size idiom, not C11 _Static_assert: -std=c99 doesn't
 * guarantee that's available. */
typedef char amirfb_arena_fits_largest_mode[
    (AMIRFB_ARENA_MIN_SIZE >= (ULONG)AMIRFB_MAX_WIDTH * AMIRFB_MAX_HEIGHT * AMIRFB_BYTESPERPIXEL)
    ? 1 : -1];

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

/* RFB TCP port (issue #66), read from the monitor icon's PORT= tooltype
 * by InitCard; defaults to AMIRFB_RFB_PORT_DEFAULT (the real RFC 6143
 * port) when absent or invalid -- same "read once at InitCard, shared via
 * the resident data segment with the RFB server task, no IPC needed"
 * pattern as g_amirfb_password above. Exists because both Copperline's
 * --hostsocket-net host and amiberry's own bsdsocket emulation bridge the
 * guest's listener straight onto a REAL host socket -- a live-test guest
 * on the standard port can collide with an already-running real VNC/
 * Screen Sharing server on the host (confirmed live: one silently ate a
 * Copperline test guest's own bind() attempts). Shipped/real deployments
 * leave the PORT tooltype at its shown-inactive default and get the
 * standard port unconditionally; live-testing enables it with a
 * different value (5901 by convention -- see tests/copperline/README.md
 * and the amiberry-live-testing skill) instead of needing a separate
 * build. */
#define AMIRFB_RFB_PORT_DEFAULT 5900
extern UWORD g_amirfb_rfb_port;

/* issue #34 (observation 7, expunge/teardown ordering): this library's
 * own name, exported so AmirfbServerTask (rfb_server.c) can OpenLibrary()
 * itself at startup and pin lib_OpenCnt above zero for as long as the
 * server process exists -- see that call site's own comment for why. */
extern const char LibName[];

#endif /* AMIRFB_CARD_H */
