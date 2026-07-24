<!--
Copyright 2026 Simon Dick
SPDX-License-Identifier: Apache-2.0
Part of p96-experiment — a clean-room reimplementation of the Picasso96 RTG stack.
Interface facts (struct field order/types/offsets, register conventions, flag bits)
derived from the CC-BY 4.0 Picasso96 SDK (c) Jens Schoenfeld / Thomas Richter (iComp)
and cross-checked against real driver binaries. See NOTICE.
-->

# The Picasso96 card/chip driver ABI (`struct BoardInfo`)

Picasso96 (P96) is the Amiga "retargetable graphics" (RTG) stack: it lets normal
AmigaOS graphics run on a third-party graphics card instead of the native Amiga
chipset. The stack splits into two cooperating halves that meet at one data
structure, **`struct BoardInfo`**:

* **`rtg.library`** — the hardware-independent *core*. It opens RTG screens,
  allocates bitmaps in card VRAM, tracks the palette and mouse sprite, and issues
  all drawing. It knows nothing about any specific card's registers.
* **the card / chip driver** — a small `.card` (and optional `.chip`) Amiga
  library, e.g. `uaegfx.card`, that knows one board. It probes and reserves the
  hardware, then **fills in a `struct BoardInfo`**: the memory pointers, the
  capability fields, and a big table of **function pointers** ("vectors") through
  which the core drives the board (set the CRTC, load the DAC, pan the display,
  and — where the hardware can accelerate — blit).

`BoardInfo` is therefore the **entire contract** between the two halves. This
document specifies that contract: who fills what, the exact register-argument
calling convention for the vectors, the capability arrays and how a mode class
indexes them, the software fallback (`*Default`) renderers the core supplies, and
the board flag bits. It is self-contained — everything needed to write a driver
against this ABI, or to write a core that calls existing driver binaries, is here.

Field names, order, and types below match the P96 SDK headers
(`boardinfo.h`, `settings.h`, `Picasso96.h`) and were verified byte-for-byte
against real driver binaries (see [Verification](#verification-the-layout-is-the-binary-contract)).

All multi-byte values are **big-endian** (Motorola 68k). The struct is a
**68k in-memory layout**, not a serialized format.

---

## 1. The binary-contract rule: 2-byte struct alignment

The single most important rule. `struct BoardInfo` is a shared binary layout: a
driver compiled by one vendor and a core compiled by another must agree on the
byte offset of every field, or the first vector call jumps through garbage.

The layout is fixed by the **AmigaOS m68k C ABI**, which uses **2-byte (word)
struct alignment for every member, including 32-bit longs and pointers**. This is
*not* the natural alignment most modern compilers use. Consequences:

* A `ULONG` or pointer following a `UWORD` sits at an **odd-word (2-byte, not
  4-byte) boundary**. For example `BoardInfo.Flags` (a `ULONG`) lands at offset
  **186**, which is 2-aligned but not 4-aligned.
* `sizeof(struct BoardInfo)` **must be 2442**. If your compile produces a
  different size, your alignment is wrong and the ABI is broken.
* Compile with the toolchain default 2-byte packing. On `m68k-amigaos-gcc` this is
  the default; **never** add `-malign-int` (it would 4-byte-align ints and shift
  every field after the first misaligned one). Building for `-mcpu=68020` (or
  higher) changes code generation but **not** struct alignment — the layout is
  identical.
* In the vector-call context, register **a6 is NOT a valid library base**. A
  driver must keep all per-instance state in the `BoardInfo` itself (see the
  `CardData[16]` / `ChipData[16]` scratch arrays), never in library globals.

Treat any change to field order or type as an ABI break.

---

## 2. Who fills what

`rtg.library` allocates and pre-initialises the `BoardInfo`, then hands it to the
driver's init entry points. Roughly:

**Core (`rtg.library`) supplies, before the driver runs:**
* Zeroes the struct, initialises the embedded exec lists
  (`ResolutionsList`, `SpecialFeatures`, `BitMapList`, `MemList`, `WaitQ`) and the
  `BoardLock` semaphore.
* Installs its own **`*Default` software renderers** into every `*Default` slot,
  and points each *main* render slot at its `*Default` twin as the baseline (see
  [§5](#5-the-default-software-renderers)).
* Supplies the VRAM allocator entry points (`AllocCardMem`, `FreeCardMem`,
  `AllocCardMemAbs`) and, at the API layer, `AllocBitMap` / `FreeBitMap` /
  `GetBitMapAttr`.

**Driver (`.card` / `.chip`) fills in, during its `FindCard` / `InitCard`:**
* Hardware pointers: `RegisterBase`, `MemoryBase`, `MemoryIOBase`, `MemorySize`.
* Identity: `BoardType`, `PaletteChipType`, `GraphicsControllerType`, `BoardName`.
* Capabilities: `RGBFormats`, the per-mode-class `Max*` arrays,
  `MaxMemorySize` / `MaxChunkSize`, `MemoryClock`, `PixelClockCount`,
  `BitsPerCannon`, and the `Flags` (`BIF_*`) bits.
* The **display-control, colour/DAC and sprite vectors** — `SetGC`, `SetDAC`,
  `SetPanning`, `SetSwitch`, `SetDisplay`, `SetColorArray`, `CalculateBytesPerRow`,
  `CalculateMemory`, `GetCompatibleFormats`, the pixel-clock hooks, `SetSprite*`,
  etc. These have **no `*Default`** — they are inherently hardware-specific and are
  the driver's responsibility.
* **Only those render vectors it can hardware-accelerate.** Anything it leaves
  alone keeps pointing at the core's `*Default` and runs on the CPU. A minimal
  driver overrides no render vectors at all and still draws correctly.

The typical control flow the core uses to bring a board up:

```
rtg_board_setup_defaults(bi)   ; zero, init lists+lock, install *Default renderers
OpenLibrary("xxx.card")        ; load the driver
driver FindCard(bi)            ; probe + reserve HW, set MemoryBase/MemorySize/RegisterBase
<core sets up its VRAM allocator over MemoryBase..MemoryBase+MemorySize>
driver InitCard(bi, tooltypes) ; fill capabilities + vectors; may load its .chip
```

---

## 3. Capability fields

The driver advertises what the board can do through scalar fields near the top of
`BoardInfo`. The core reads these when building the display database and when
choosing/clamping modes.

| Field | Type | Meaning |
|---|---|---|
| `RegisterBase` | `UBYTE *` | MMIO register aperture base |
| `MemoryBase` | `UBYTE *` | linear VRAM aperture base (the frame buffer lives here) |
| `MemoryIOBase` | `UBYTE *` | secondary/IO VRAM aperture (banked or endian-swapped access) |
| `MemorySize` | `ULONG` | total VRAM in bytes |
| `BoardName` | `char *` | human-readable board name |
| `BoardType` | `BTYPE` | enum board identity, e.g. `BT_uaegfx`, `BT_PicassoIV` (assigned by iComp) |
| `PaletteChipType` | `PCTYPE` | RAMDAC / palette-chip identity |
| `GraphicsControllerType` | `GCTYPE` | graphics-controller identity |
| `BitsPerCannon` | `UWORD` | DAC precision per colour channel (typically 6 or 8) |
| `Flags` | `ULONG` | `BIF_*` capability/behaviour bits (see [§7](#7-board-flags-bib_--bif_)) |
| `ChipFlags` | `UWORD` | chip-driver private flags |
| `CardFlags` | `ULONG` | card-driver private flags |
| `SoftSpriteFlags` | `UWORD` | formats for which a software sprite is needed |
| `BoardNum` | `UWORD` | this board's index when several are present |
| `RGBFormats` | `UWORD` | bitmask of `RGBFF_*` pixel formats the board's frame buffer can scan out |
| `MaxHorValue[MAXMODES]` | `UWORD[5]` | max horizontal total (pixels), indexed by mode class |
| `MaxVerValue[MAXMODES]` | `UWORD[5]` | max vertical total (lines), by mode class |
| `MaxHorResolution[MAXMODES]` | `UWORD[5]` | max displayable width, by mode class |
| `MaxVerResolution[MAXMODES]` | `UWORD[5]` | max displayable height, by mode class |
| `MaxMemorySize` | `ULONG` | largest single allocatable region |
| `MaxChunkSize` | `ULONG` | largest single contiguous chunk |
| `MemoryClock` | `ULONG` | memory clock (Hz), 0 if not applicable |
| `PixelClockCount[MAXMODES]` | `ULONG[5]` | number of discrete pixel clocks available, by mode class |

The `Max*` and `PixelClockCount` arrays are indexed by the **mode class** enum
(see [§6](#6-the-mode-class-enum)); e.g. `MaxHorResolution[TRUECOLOR]` is the
widest true-colour display the board supports, which may be smaller than
`MaxHorResolution[CHUNKY]` because deeper pixels need more bandwidth.

### Pixel formats (`RGBFTYPE` / `RGBFF_*`)

`RGBFTYPE` is the enum of concrete pixel layouts; `RGBFF_x == (1 << RGBFB_x)` gives
a bit for each so a set of formats can be passed as a mask (as in `RGBFormats`).

| `RGBFB_*` (enum, = bit index) | Bits | Layout |
|---|---|---|
| `RGBFB_NONE` (alias `RGBFB_PLANAR`) | — | Amiga planar (no chunky buffer) |
| `RGBFB_CLUT` (alias `RGBFB_CHUNKY`) | 8 | palette-indexed chunky |
| `RGBFB_R8G8B8` / `RGBFB_B8G8R8` | 24 | true-colour RGB / BGR |
| `RGBFB_R5G6B5PC` / `RGBFB_R5G5B5PC` | 16/15 | hi-colour, byte-swapped ("PC") |
| `RGBFB_R5G6B5` / `RGBFB_R5G5B5` | 16/15 | hi-colour, big-endian |
| `RGBFB_B5G6R5PC` / `RGBFB_B5G5R5PC` | 16/15 | hi-colour BGR, byte-swapped |
| `RGBFB_A8R8G8B8` / `RGBFB_A8B8G8R8` | 32 | true-alpha ARGB / ABGR |
| `RGBFB_R8G8B8A8` / `RGBFB_B8G8R8A8` | 32 | true-alpha RGBA / BGRA |
| `RGBFB_YUV*` | — | YUV/YCbCr overlay formats |

Convenience masks group these by class: `RGBFF_HICOLOR`, `RGBFF_TRUECOLOR`,
`RGBFF_TRUEALPHA`. Note the scan-out byte order matters: the 32-bit DAC format a
particular card presents (e.g. RGBA vs ARGB) is a hardware fact the driver must
report accurately, or the display is corrupt despite byte-correct VRAM.

---

## 4. The register-argument calling convention

Every vector in `BoardInfo` is a **registerised** 68k function: arguments are
passed in specific CPU registers, not on the stack. The header expresses this with
per-argument macros:

```c
#define __REGA0(x) x __asm("a0")     /* ... a1,a2,a3 ... */
#define __REGD0(x) x __asm("d0")     /* ... d1..d7 ... */
```

so a declaration like

```c
void ASM (*FillRect)(__REGA0(struct BoardInfo *), __REGA1(struct RenderInfo *),
                     __REGD0(WORD x), __REGD1(WORD y), __REGD2(WORD w), __REGD3(WORD h),
                     __REGD4(ULONG color), __REGD5(UBYTE mask), __REGD7(RGBFTYPE));
```

means: `a0` = the `BoardInfo *`, `a1` = the surface's `RenderInfo *`, `d0..d3` =
the rectangle, `d4` = colour, `d5` = mask, `d7` = the pixel format. On GCC this is
written `__asm("a0")` etc. on each parameter (see `rtg_defaults.h`).

Conventions that hold across the table:

* **`a0` is always `struct BoardInfo *`** — the first argument of every vector.
* **`d7` is `RGBFTYPE`** — the pixel format — on nearly every display and render
  vector. (A few `BlitPlanar2*` vectors reuse `d7` for a pen `mask` instead,
  because the destination format is carried by the `RenderInfo`.)
* The **surface** to draw into is a `struct RenderInfo *` in `a1`:
  `{ APTR Memory; WORD BytesPerRow; WORD pad; RGBFTYPE RGBFormat; }` — base
  pointer, stride, and format of the target rectangle's memory.
* Coordinate/size args are `WORD`/`UWORD`/`SHORT`. **Gotcha:** because immediates
  are frequently loaded with `move.w`, a 16-bit argument can arrive with a dirty
  high word — a vector implementation must **mask or sign-extend each argument to
  its declared ABI width** before use.
* `a6` is **not** a library base here (see [§1](#1-the-binary-contract-rule-2-byte-struct-alignment)).

---

## 5. The `*Default` software renderers

For each accelerable drawing operation the ABI defines **two adjacent slots**: the
*main* vector (e.g. `FillRect`) and its **`*Default` twin** (e.g.
`FillRectDefault`). The `*Default` slot always holds the core's **CPU
implementation**; the main slot is what the core actually calls.

The wiring rule (implemented in the core's board setup):

1. The core installs its `*Default` renderer into every `*Default` slot.
2. The core points each **main slot at its own `*Default`** — the pre-driver
   baseline.
3. The driver's `InitCard` then **overwrites only the main slots it can
   hardware-accelerate**, leaving `*Default` untouched.

So the main slot is "the fastest path available": hardware if the driver provided
one, else the CPU fallback. A driver that accelerates nothing draws entirely
through the CPU `*Default`s and is still correct. A driver can also *call* a
`*Default` itself (e.g. to handle a pixel format its blitter can't).

The core provides these CPU renderers (register signatures as in
`rtg_defaults.h`; each takes `BoardInfo *` in `a0`, the target `RenderInfo *` in
`a1`, and `RGBFTYPE` in `d7`):

| `*Default` renderer | Extra register args | Operation |
|---|---|---|
| `FillRectDefault` | `d0..d3` = x,y,w,h; `d4` = color; `d5` = mask | solid rectangle fill |
| `InvertRectDefault` | `d0..d3` = x,y,w,h; `d4` = mask | invert a rectangle |
| `BlitRectDefault` | `d0,d1` = sx,sy; `d2,d3` = dx,dy; `d4,d5` = w,h; `d6` = mask | copy a rect within one surface |
| `BlitRectNoMaskCompleteDefault` | `a2` = dst `RenderInfo`; `d0..d5` = sx,sy,dx,dy,w,h; `d6` = minterm | copy a rect between two surfaces |
| `BlitTemplateDefault` | `a2` = `Template *`; `d0..d3` = x,y,w,h; `d4` = mask | 1-bpp stencil → FgPen/BgPen |
| `BlitPatternDefault` | `a2` = `Pattern *`; `d0..d3` = x,y,w,h; `d4` = mask | tiled 1-bpp two-colour area fill |
| `DrawLineDefault` | `a2` = `Line *`; `d0` = mask | Bresenham line (params pre-computed in `Line`) |
| `BlitPlanar2ChunkyDefault` | `a1` = source `BitMap *`; `a2` = dst `RenderInfo`; `d0..d5` = sx,sy,dx,dy,w,h; `d6` = minterm; `d7` = pen mask | Amiga planar → chunky (CLUT) |
| `BlitPlanar2DirectDefault` | `a1` = `BitMap *`; `a2` = dst `RenderInfo`; `a3` = `ColorIndexMapping *`; `d0..d5` = sx,sy,dx,dy,w,h; `d6` = minterm; `d7` = pen mask | Amiga planar → true-colour, pen→pixel expansion |

Note that `BlitPlanar2Chunky` / `BlitPlanar2Direct` take the **source** `BitMap *`
in `a1` (not a `RenderInfo`) because the source is an ordinary Amiga planar bitmap,
and the destination `RenderInfo` moves to `a2`; here `d7` carries the pen `mask`
and the destination format comes from the `RenderInfo.RGBFormat`.

The `Template`, `Pattern` and `Line` argument structs (offset/pen/drawmode
descriptors) are defined alongside `BoardInfo` in `boardinfo.h`.

Other operations in the table follow the same main/`*Default` pairing —
`ScrollPlanar` / `ScrollPlanarDefault`, `UpdatePlanar` / `UpdatePlanarDefault`,
`WriteYUVRect` / `WriteYUVRectDefault`, `EnableSoftSprite` /
`EnableSoftSpriteDefault`.

---

## 6. The mode-class enum

The `Max*` and `PixelClockCount` capability arrays are indexed by **pixel depth
class**, defined in `settings.h`:

```c
enum { PLANAR, CHUNKY, HICOLOR, TRUECOLOR, TRUEALPHA, MAXMODES };  /* MAXMODES == 5 */
```

| Index | Class | Frame-buffer format |
|---|---|---|
| 0 | `PLANAR` | Amiga planar (bit-plane) |
| 1 | `CHUNKY` | 8-bit palette (CLUT) |
| 2 | `HICOLOR` | 15/16-bit |
| 3 | `TRUECOLOR` | 24-bit |
| 4 | `TRUEALPHA` | 32-bit |
| 5 | `MAXMODES` | array bound (not a class) |

`MAXMODES` is the bound of all four `Max*` arrays and `PixelClockCount`, so a
driver reports, per depth class, the board's max total/resolution and the count of
available pixel clocks.

### `struct ModeInfo` — the timing passed to `SetGC`

A concrete resolution+timing (one CRTC program) is a `struct ModeInfo`, passed to
`SetGC` (in `a1`) when the core establishes a display, and referenced by the
pixel-clock and memory-calculation vectors. Its fields (see `settings.h`):

| Field | Type | Meaning |
|---|---|---|
| `Node` | `struct Node` | list linkage / name |
| `OpenCount` | `WORD` | reference count |
| `Active` | `BOOL` | mode currently in use |
| `Width`, `Height` | `UWORD` | displayed pixels/lines |
| `Depth` | `UBYTE` | bits per pixel |
| `Flags` | `UBYTE` | `GMF_*` (interlace, doublescan, sync polarity, …) |
| `HorTotal`, `HorBlankSize`, `HorSyncStart`, `HorSyncSize` | `UWORD` | horizontal CRTC timing |
| `HorSyncSkew`, `HorEnableSkew` | `UBYTE` | horizontal skews |
| `VerTotal`, `VerBlankSize`, `VerSyncStart`, `VerSyncSize` | `UWORD` | vertical CRTC timing |
| `pll1` / `pll2` | `union UBYTE` | `Clock`/`ClockDivide` or PLL `Numerator`/`Denominator` |
| `PixelClock` | `ULONG` | pixel clock (Hz) |

---

## 7. Board flags (`BIB_*` / `BIF_*`)

`BoardInfo.Flags` is a `ULONG`. Bits **0–15** describe hardware behaviour the core
must honour; bits **16–31** are user/behavioural. `BIB_x` is the **bit number**;
`BIF_x == (1 << BIB_x)` is the mask. The driver sets these in `InitCard`.

Hardware-behaviour bits (0–15):

| Bit | `BIB_*` | Meaning |
|---|---|---|
| 0 | `HARDWARESPRITE` | board has a hardware mouse sprite |
| 1 | `NOMEMORYMODEMIX` | cannot mix pixel formats in VRAM at once |
| 2 | `NEEDSALIGNMENT` | bitmaps need extra row alignment |
| 3 | `CACHEMODECHANGE` | mode changes should be cached/deferred |
| 4 | `VBLANKINTERRUPT` | provides a real vblank interrupt |
| 5 | `HASSPRITEBUFFER` | separate sprite image buffer |
| 6 | `VGASCREENSPLIT` | supports VGA hardware screen split |
| 7 | `DBLCLOCKHALFSPRITEX` | sprite X halves under pixel-doubling |
| 8 | `DBLSCANDBLSPRITEY` | sprite Y doubles under double-scan |
| 9 | `ILACEHALFSPRITEY` | sprite Y halves under interlace |
| 10 | `ILACEDBLROWOFFSET` | doubled row offset under interlace |
| 11 | `INTERNALMODESONLY` | only the board's built-in modes may be used (no user timings) |
| 12 | `FLICKERFIXER` | has a flicker-fixer |
| 13 | `VIDEOCAPTURE` | has video capture |
| 14 | `VIDEOWINDOW` | has a video overlay window |
| 15 | `BLITTER` | has an acceleration blitter |

User/behaviour bits (16–31):

| Bit | `BIB_*` | Meaning |
|---|---|---|
| 16 | `HIRESSPRITE` | double-width sprite |
| 17 | `BIGSPRITE` | double-size sprite |
| 18 | `BORDEROVERRIDE` | driver overrides border handling |
| 19 | `BORDERBLANK` | blank the border |
| 20 | `INDISPLAYCHAIN` | board is in the display pass-through chain |
| 21 | `QUIET` | suppress mode-switch UI |
| 22 | `NOMASKBLITS` (alias `IGNOREMASK`) | ignore the plane mask on blits |
| 23 | `NOP2CBLITS` (alias `NOC2PBLITS`) | no planar↔chunky hardware blits |
| 24 | `NOBLITTER` | do not use the blitter |
| 25 | `SYSTEM2SCREENBLITS` | allow system-RAM → screen blits |
| 26 | `GRANTDIRECTACCESS` | allow direct VRAM access by clients |
| 27 | `PALETTESWITCH` | palette can be switched per display |
| 28 | `DACSWITCH` | DAC format can be switched |
| 29 | `NOMASKEDBLITS` | no masked blits |
| 31 | `OVERCLOCK` | allow pixel-clock overclocking |

Sprite geometry limits `MAXSPRITEWIDTH` (32) and `MAXSPRITEHEIGHT` (48) bound the
hardware/software mouse sprite.

---

## 8. The function-vector table (categorised)

All vectors take `struct BoardInfo *` in `a0`. Below, "→ Default" marks the ones
with a paired CPU `*Default` slot (see [§5](#5-the-default-software-renderers)); the
rest are the driver's responsibility (no fallback).

### Display control

| Vector | Register args (besides `a0`) | Role |
|---|---|---|
| `SetGC` | `a1` = `ModeInfo *`; `d0` = border BOOL | program the CRTC for a mode |
| `SetPanning` | `a1` = VRAM base; `d0` = width; `d1,d2` = xoffset,yoffset; `d7` = format | set scan-out origin/stride |
| `SetDisplay` | `d0` = BOOL | enable/blank the display output |
| `SetSwitch` | `d0` = BOOL | switch monitor between Amiga and RTG |
| `CalculateBytesPerRow` | `d0` = width; `d1` = ?; `a1` = `ModeInfo *`; `d7` = format | stride for a width/format |
| `CalculateMemory` | `a1` = memory; `d0` = `RenderInfo *`; `d7` = format | adjust/align a memory pointer |
| `GetCompatibleFormats` | `d7` = format | which formats can coexist |
| `ResolvePixelClock` | `a1` = `ModeInfo *`; `d0` = clock; `d7` = format | pick nearest achievable clock |
| `GetPixelClock` | `a1` = `ModeInfo *`; `d0` = index; `d7` = format | enumerate available clocks |
| `SetClock` | — | load the resolved pixel clock |
| `SetMemoryMode` | `d7` = format | set VRAM access mode for a format |
| `SetWriteMask` / `SetClearMask` / `SetReadPlane` | `d0` = UBYTE | planar mask/plane controls |
| `WaitVerticalSync` | `d0` = BOOL | wait for vblank |
| `GetVSyncState` / `GetVBeamPos` | `d0` = BOOL / — | vblank state / beam position |
| `SetDPMSLevel` | `d0` = `DPMS_*` | monitor power state |
| `SetInterrupt` | `d0` = BOOL | enable board interrupt |
| `WaitBlitter` | — | wait for the accelerator to idle |

### Colour & DAC

| Vector | Register args (besides `a0`) | Role |
|---|---|---|
| `SetColorArray` | `d0` = start index; `d1` = count | load palette entries from `CLUT[]` |
| `SetDAC` | `d0` = ?; `d7` = format | set the RAMDAC output format |

### Memory / bitmap

| Vector | Register args (besides `a0`) | Role |
|---|---|---|
| `AllocCardMem` | `d0` = size; `d1` = force; `d2` = system; `d3` = bytesperrow; `a1` = `ModeInfo *`; `d7` = format | allocate VRAM |
| `FreeCardMem` | `a1` = base | free VRAM |
| `AllocCardMemAbs` | `d0` = size; `a1` = target addr | allocate at a fixed address |
| `AllocBitMap` / `FreeBitMap` | `d0,d1` = w,h / `a1` = bitmap; `a1`/`a2` = taglist | allocate/free a board bitmap |
| `GetBitMapAttr` | `a1` = bitmap; `d0` = attr | query a bitmap attribute (`GBMA_*`) |

### Render (each with a `*Default` twin — see [§5](#5-the-default-software-renderers))

`FillRect` → Default · `InvertRect` → Default · `BlitRect` → Default ·
`BlitRectNoMaskComplete` → Default · `BlitTemplate` → Default ·
`BlitPattern` → Default · `DrawLine` → Default · `BlitPlanar2Chunky` → Default ·
`BlitPlanar2Direct` → Default · `ScrollPlanar` → Default · `UpdatePlanar` →
Default · `WriteYUVRect` → Default · `EnableSoftSprite` → Default.

### Sprite

| Vector | Register args (besides `a0`) | Role |
|---|---|---|
| `SetSprite` | `d0` = BOOL enable; `d7` = format | enable/disable the mouse sprite |
| `SetSpritePosition` | `d0,d1` = x,y; `d7` = format | move the sprite |
| `SetSpriteImage` | `d7` = format | upload the sprite image (from `MouseImage`) |
| `SetSpriteColor` | `d0` = index; `d1,d2,d3` = r,g,b; `d7` = format | set a sprite colour |

### Feature (optional hardware sub-features)

`CreateFeature` / `SetFeatureAttrs` / `GetFeatureAttrs` / `DeleteFeature` manage
`SpecialFeature`s (flicker-fixer, video capture/window) via `FA_*` tags.

---

## 9. Runtime / display state (core-maintained)

Below the vector table, `BoardInfo` carries the live display state the core keeps
across the driver's back. Drivers read these; they don't own them. Notable fields:

* `ModeInfo`, `RGBFormat`, `Depth`, `XOffset`, `YOffset`, `Border`, `Mask`,
  `ClearMask` — the current display program.
* `CLUT[256]` (`struct CLUTEntry { UBYTE Red, Green, Blue; }`) — the palette the
  driver loads via `SetColorArray`; `SecondaryCLUT[256]` for a second display.
* `ViewPort`, `VisibleBitMap`, `BitMapExtra` — the on-screen bitmap and its
  board association (`BitMapExtra.Width` supplies the **scan-out stride**, not a
  `SetPanning` argument).
* Mouse-sprite state: `MouseX/Y`, `MouseWidth/Height`, `MouseImage`, `MousePens`,
  `MouseChunky`, `MouseRendered`, `MouseSaveBuffer`, `HostMouseImage`.
* `CardData[16]` / `ChipData[16]` — **per-instance scratch** for the card/chip
  driver (its "globals", since `a6` is unusable in vector context).
* Timing/vblank: `SyncTime`, `SyncPeriod`, `SoftVBlankPort`, `WaitQ`.
* `MonitorWidth`, `MonitorHeight`, `DisplayMemory`, `MaxBMWidth`, `MaxBMHeight`.

`CardBase` / `ChipBase` point at the two driver libraries; `ExecBase` / `UtilBase`
give the driver its system-library bases.

---

## Verification: the layout is the binary contract

Because a mismatch is silent and fatal, the layout is verified two ways against the
real P96 headers/binaries:

1. **Static assertion table** — a committed set of `_Static_assert`s pins the
   offset of every field and `sizeof(struct BoardInfo) == 2442`. Archive-independent
   and part of the normal build.
2. **DWARF offset diff** — both our header and the real SDK header are compiled with
   debug info; member offsets are dumped and diffed field-by-field. This confirmed
   all fields match through the entire vector table and the trailing state, with
   `sizeof == 2442`.

**Key sizes that must not drift:** `sizeof(struct BoardInfo) == 2442`,
`sizeof(struct ModeInfo) == 48`, `MAXMODES == 5`. The function-pointer table begins
partway through the struct; `Flags` sits at the 2-byte-aligned offset **186**.

If you port this ABI, reproduce these numbers first — they are the contract, and
everything else follows from getting the alignment right (see
[§1](#1-the-binary-contract-rule-2-byte-struct-alignment)).
