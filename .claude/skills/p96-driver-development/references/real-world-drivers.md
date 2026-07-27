# Modern C drivers in the wild

The bundled iComp examples are 1990s assembly for VGA chips. Three actively maintained
C drivers for modern hardware show what the API looks like today, and they settle
several questions the official docs leave open. All three target boards with a linear
framebuffer and no VGA legacy — much closer to a new FPGA, PiStorm or virtual board than
the Cirrus example is.

| Driver | Board | Language | Notes |
|---|---|---|---|
| [ZZ9000.card](https://github.com/BlitterStudio/zz9000-drivers) (`rtg/mntgfx-gcc.c`) | MNT ZZ9000, Zorro II/III FPGA | C, GCC | ~2500 lines. Firmware-assisted blitter, overlay/PIP, DPMS. The most feature-complete modern example. |
| [VideoCore.card](https://github.com/michalsc/VideoCore.card) | Raspberry Pi VideoCore under Emu68 | C, GCC | Installs essentially the whole BoardInfo API including the undocumented entries. Discovery via `devicetree.resource`. |
| [mntgfx.card](https://github.com/mntmn/amiga2000-gfxcard) (`drivers/gfx`, `drivers/gfx_vbcc`) | MNT VA2000 | C, GCC and vbcc | The minimal end. Works from a re-derived header, not the official one. |

## Contents

- [Pure C is entirely viable](#pure-c-is-entirely-viable)
- [Where a6 actually points](#where-a6-actually-points)
- [The register-preserving problem is usually moot](#the-register-preserving-problem-is-usually-moot)
- [How strictly is the no-globals rule followed](#how-strictly-is-the-no-globals-rule-followed)
- [CardData in C](#carddata-in-c)
- [Discovery beyond AutoConfig](#discovery-beyond-autoconfig)
- [Advertise only what the hardware really does](#advertise-only-what-the-hardware-really-does)
- [Undocumented functions are real](#undocumented-functions-are-real)
- [Header divergence](#header-divergence)

---

## Pure C is entirely viable

No assembly file is required. Two idioms, both in production:

**RomTag as a C struct** (VideoCore) — the cleanest:

```c
const struct Resident RomTag __attribute__((used)) = {
    RTC_MATCHWORD,
    (struct Resident *)&RomTag,
    (APTR)&deviceEnd,
    RTF_AUTOINIT,
    VC4CARD_VERSION,
    NT_LIBRARY,
    VC4CARD_PRIORITY,
    (char *)((intptr_t)&deviceName),
    (char *)((intptr_t)&deviceIdString),
    (APTR)InitTable,
};

static const uint32_t vc4_functions[] = {
    (uint32_t)OpenLib, (uint32_t)CloseLib, (uint32_t)ExpungeLib, (uint32_t)ExtFunc,
    (uint32_t)FindCard,        /* -0x1e */
    (uint32_t)InitCard,        /* -0x24 */
    -1
};

const uint32_t InitTable[4] = { sizeof(struct VC4Base), (uint32_t)vc4_functions, 0, (uint32_t)vc4_Init };
```

**RomTag as inline asm inside the C file** (ZZ9000) — when you want exact control of
placement:

```c
asm("romtag:                        \n"
    "    dc.w  " XSTR(RTC_MATCHWORD) "\n"
    "    dc.l  romtag                \n"
    "    dc.l  endcode               \n"
    "    dc.b  " XSTR(RTF_AUTOINIT)  "\n"
    ...
    "endcode:                        \n");
```

Both rely on a `_start()` returning −1 so the file isn't runnable, and on the linker
keeping the RomTag first. ZZ9000 uses `__attribute__((no_reorder))` on `_start` and
`__saveds` on every library entry point; with `-fbaserel` you need `__saveds` (or an
equivalent a4 setup) on anything the system calls into, or your globals resolve against
whatever a4 happened to hold.

The vbcc route uses `ADDTABL_1(InitCard, a0)`-style macros to build the same table.

## Where a6 actually points

This is a distinction worth getting right, and the docs state it in one sentence that is
easy to misread.

- **`FindCard`, `InitCard`, `InitChip` are ordinary library vectors.** They are called
  through the LVO, so **`a6` is your library base**, exactly as in any Amiga library.
  The PiccoloSD64 assembly reads `card_ExecBase(a6)` and `card_ExpansionBase(a6)`
  directly; VideoCore declares them with an explicit `a6` argument:

  ```c
  static int FindCard(REGARG(struct BoardInfo *bi, "a0"),
                      REGARG(struct VC4Base *VC4Base, "a6"));
  static int InitCard(REGARG(struct BoardInfo *bi, "a0"),
                      REGARG(const char **ToolTypes, "a1"),
                      REGARG(struct VC4Base *VC4Base, "a6"));
  ```

- **The BoardInfo function pointers are not library vectors.** `rtg.library` calls them
  directly, and `a6` holds something unspecified. This is where you have no library base.

The idiom for recovering it: the driver stores its own base in `bi->CardBase` during
`InitCard`, and every callback reads it back.

```c
/* in InitCard */
bi->CardBase = (struct CardBase *)VC4Base;

/* in every callback */
void SetPanning(REGARG(struct BoardInfo *b, "a0"), ...)
{
    struct VC4Base *VC4Base = (struct VC4Base *)b->CardBase;
    struct ExecBase *SysBase = VC4Base->vc4_SysBase;
    ...
}
```

Both ZZ9000 and VideoCore do exactly this. A chip driver uses `bi->ChipBase` the same
way. Note that `bi->ExecBase` and `bi->UtilBase` are supplied by P96 regardless, so
simple callbacks often need nothing more than those.

## The register-preserving problem is usually moot

`SetMemoryMode` and `SetWriteMask` are documented as having to preserve every register,
which for a C driver implies an assembly wrapper. In practice, none of the three drivers
has one — because on a linear-framebuffer board all four of these functions are empty:

```c
void SetMemoryMode(REGARG(struct BoardInfo *b, "a0"), REGARG(RGBFTYPE format, "d7")) { }
void SetWriteMask (REGARG(struct BoardInfo *b, "a0"), REGARG(UBYTE mask, "d0"))     { }
void SetClearMask (REGARG(struct BoardInfo *b, "a0"), REGARG(UBYTE mask, "d0"))     { }
void SetReadPlane (REGARG(struct BoardInfo *b, "a0"), REGARG(UBYTE plane, "d0"))    { }
```

An empty function compiles to `rts` and clobbers nothing, so the contract is satisfied
for free. There is no aperture to switch and no VGA plane machinery to drive.

**The rule to carry forward:** you only need the assembly wrapper if `SetMemoryMode` or
`SetWriteMask` has a real body — i.e. if your board has multiple apertures or genuine
VGA planar support. If it has neither, install the empty C functions directly and move
on. Install them anyway rather than leaving the pointers null.

## How strictly is the no-globals rule followed

Honestly: less strictly than the documentation demands. ZZ9000 keeps
`static struct GFXBase *_gfxbase`, `static struct ConfigDev *reserved_cd`, a static
blitter register cache and a `SysBase` global. That is a deliberate trade — the driver
does not expect two ZZ9000s in one machine.

The rule is still the right default, and the reason is unchanged: one driver image
serving two boards will share every static, producing intermittent corruption that is
very expensive to diagnose. If you knowingly opt out, opt out consciously and document
it, and keep genuinely per-board state in `CardData` regardless. ZZ9000 does that part
properly.

Read-only data — const clock tables, mode tables, strings — is not state and is safe to
share.

## CardData in C

The assembly convention of aliasing `ChipData`/`CardData` slots translates directly.
ZZ9000 names its slots:

```c
#define ZZ_CARD_DATA_GFXDATA            0
#define ZZ_CARD_DATA_SCANDBL_800X600    1
#define ZZ_CARD_DATA_NSVSYNC            2
#define ZZ_CARD_DATA_MONITOR_SWITCH     3
#define ZZ_CARD_DATA_DISPLAY_ENABLED    4
#define ZZ_CARD_DATA_SECONDARY_PALETTE  5
#define ZZ_CARD_DATA_OFFSCREEN_BITMAPS  6
#define ZZ_CARD_DATA_VIDEO_OVERLAY      7

static inline volatile struct GFXData *zz_gfxdata(struct BoardInfo *b) {
    return (volatile struct GFXData *)b->CardData[ZZ_CARD_DATA_GFXDATA];
}
```

Sixteen longwords goes further than it sounds if you spend one of them on a pointer to a
larger allocated block, which is what slot 0 does here.

## Discovery beyond AutoConfig

`FindCard` does not have to use `expansion.library`. VideoCore opens
`devicetree.resource` and returns 0 if it is absent, which doubles as an "am I running
under Emu68 at all" check. The general shape holds: probe for your hardware, claim one
unclaimed instance, return FALSE if there is nothing to claim.

VideoCore also adds a nice touch — holding either shift key during boot makes `FindCard`
return 0, so a bad driver can't lock you out of your machine:

```c
if (OpenDevice((STRPTR)"input.device", 0, &io, 0) == 0) {
    UWORD qual = PeekQualifier();
    CloseDevice(&io);
    if (qual & (IEQUALIFIER_LSHIFT | IEQUALIFIER_RSHIFT))
        return 0;
}
```

Worth copying into any driver you are still bringing up.

## Advertise only what the hardware really does

ZZ9000 restricts `RGBFormats` to the formats its firmware interprets natively, with the
reasoning in a comment: RGBA and the PC/BGR 15-bit variants differ in byte or component
order, and the firmware has only one 32-bit mode and one RGB555 mode. Advertising a
format you approximate produces wrong colours in exactly the applications that ask for
it specifically.

The same driver gates features on firmware revision (`OFFSCREEN_BITMAPS_MIN_FWREV`,
`VIDEO_OVERLAY_MIN_FWREV`, `DPMS_MIN_FWREV`) and only sets the corresponding flags and
function pointers when the running firmware supports them. If your board's capabilities
depend on a bitstream or firmware version, decide in `InitCard` and set `Flags`
accordingly rather than assuming.

## Undocumented functions are real

VideoCore installs `ScrollPlanar`, `UpdatePlanar`, `WriteYUVRect`, `GetVBeamPos`,
`AllocBitMap`, `FreeBitMap` and `GetBitMapAttr` alongside the documented set. These
appear in `boardinfo.h` but not on the wiki. They are optional — P96 has defaults — but
they exist and are worth knowing about if you are chasing a performance problem or
implementing an overlay.

## A working driver can still be wrong

ZZ9000.card declares `SetPanning`'s height argument as `__REGD4(UWORD height)`. The
library actually passes it in `d3`, and has done since at least P96 3.4.0 — verified by
disassembling 3.4.0, 3.5.0 and 3.6.2 (see `verifying.md`). The declaration was never
correct for any 3.x release. The driver works anyway, because it never reads the
parameter: the declaration is the only place the word `height` appears in the function.

This is worth internalising before treating any driver as a reference. A driver
validates the paths it exercises and nothing else. Copying a prototype from working code
copies its latent defects too.

## Header divergence

There is no single canonical `boardinfo.h` in circulation. The copies bundled with these
three drivers differ from each other and from P96 3.6.0 in length, in which fields
exist, and — importantly — in at least one register assignment. See the `SetPanning`
note in `functions-core.md`. When porting code between drivers, diff the headers first;
do not assume a struct field or a register annotation carried over.
