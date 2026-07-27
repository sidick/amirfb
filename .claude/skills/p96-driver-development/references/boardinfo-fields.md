# BoardInfo constant data and flags

Everything a card or chip driver fills in *before* the display works. Exact types and
offsets: `source/include/boardinfo.h` and `source/include/boardinfo.i`.

## Contents

- [Memory map fields](#memory-map-fields)
- [Bitmap size limits](#bitmap-size-limits)
- [Identification fields](#identification-fields)
- [Pixel format fields](#pixel-format-fields)
- [Mode limit arrays](#mode-limit-arrays)
- [Flags — hardware capability bits](#flags--hardware-capability-bits-015)
- [Flags — bits set by rtg.library and Tool Types](#flags--bits-set-by-rtglibrary-and-tool-types-1631)
- [Driver-private fields](#driver-private-fields)
- [Who fills in what](#who-fills-in-what)

## Memory map fields

**`RegisterBase`** — base of the port-addressed legacy VGA register bank in the 68k
address map. `rtg.library` never dereferences it; it exists so the card driver can hand
it to the chip driver. VGA registers sit at their usual offsets from here (sequencer
index at `+0x3c4`, etc.). Optional if the chip has no port registers.

**`MemoryBase`** — base of the board's video RAM in the 68k map. `rtg.library`
administers and directly accesses this memory.

**`MemoryIOBase`** — base of memory-mapped (non-port) chip registers, if any. Leave
untouched when the chip has none. Third-party 3D drivers may use it to reach the
chip's 3D engine.

**`MemorySize`** — video RAM in bytes available *to P96*, i.e. after subtracting
anything the driver reserves for itself (sprite images, blit scratch, save buffers).
This is the pool P96 allocates screen and off-screen bitmaps from.

**`MaxPlanarMemory`** — bytes available *per plane* in legacy VGA planar mode. Left at
0, P96 assumes `min(MemorySize / 4, 256K)`. New in V42 (P96 3.0). P96 switches planes
via `SetWriteMask` / `SetReadPlane` / `SetClearMask`.

**`MemorySpaceBase` / `MemorySpaceSize`** — base and total size of *all* aperture
regions of the board in the 68k map. Used to set 040/060 MMU cache mode to
non-serialised / imprecise. Must be valid if you set `BIB_CACHEMODECHANGE`. When the
board exposes its RAM through several apertures (e.g. plain and byte-swapped),
`MemorySpaceSize` covers all of them and is larger than `MemorySize`, because the RAM
can only be allocated once but appears in every aperture.

## Bitmap size limits

**`MaxBMWidth` / `MaxBMHeight`** — the largest bitmap (on- or off-screen, panning
included) the board can hold, in pixels. Allocations beyond these fail immediately.
Both default to 4096.

## Identification fields

**`BoardName`** — pointer to the human-readable board name shown in dialogs
("PicassoIV"). Supplied by the card driver.

**`BoardType`** — a `BTYPE` enum value, and the driver's **only** board-identity
responsibility. The bundled iComp reference driver's entire contribution is
`move.l #BT_PiccoloSD64,(gbi_BoardType,a2)`.

Verified uses, against P96 3.5.0 and 3.6.2:

- **It gates the settings machinery, and therefore all real modes.** `AttachSettings`
  holds a hardcoded whitelist of registered board names and refuses anything else, so a
  board on `BT_Prototype7` can never have a `Devs:Picasso96Settings` attached. This is
  the single most consequential use — see `references/mode-registration.md`, which has
  the full whitelist and the failure it produces.
- **`rtg.library` workarounds.** Only two boards are special-cased. In 43.760 the field
  (offset 0xAA) is read in seven places; two select an alternate data table when the type
  is 21 (`BT_CVisionPPC`), one branches on 16 (`BT_Altais`) or 21, and the rest is
  settings-association logic. Avoid impersonating either of those two.
- **The preferences program.** `P96Prefs` carries a name table indexed by BoardType from
  index 0 (`"none"`) through the enum in order.
- **Settings association.** `struct Settings` holds a `BoardType` and a `LocalOrdering`
  field for assigning saved settings to the *n*th board of a given type.

`BoardType` does not gate basic operation — a board on `BT_Prototype7` initialises,
enumerates, opens screens and renders fine. What it gates is everything downstream of a
settings-attached mode, which includes the entire display-activation vector group.

Request a real `BTYPE` from iComp (jens@icomp.de,
thomas.richter@alumni.tu-berlin.de) for anything you intend to ship — they assign them to
community projects (`BT_MNT_VA2000`, `BT_MNT_ZZ9000`, `BT_PiStorm` are all whitelisted).
Use `BT_Prototype7` meanwhile, and see `mode-registration.md` for the masquerade
workaround if you need working modes before an assignment arrives.

**`PaletteChipType`** — a `PCTYPE` value naming the RAMDAC. When the RAMDAC is internal
to the graphics chip, this equals the chip type and the chip driver can set it.

**`GraphicsControllerType`** — a `GCTYPE` value naming the VGA chip. Set by the chip
driver.

**`BitsPerCannon`** — significant bits per colour gun in CLUT modes, normally 6 or 8.
`SetColorArray` uses it to scale the always-8-bit CLUT entries down to hardware
precision.

## Pixel format fields

**`RGBFormats`** — bitmask (`RGBFF_*`) of every pixel format the chip/DAC combination
can produce. Example from the Cirrus GD542x driver:
`RGBFF_PLANAR|RGBFF_CHUNKY|RGBFF_B8G8R8|RGBFF_R5G6B5PC|RGBFF_R5G5B5PC`.

**`SoftSpriteFlags`** — bitmask of formats in which the hardware sprite is *not*
usable, so P96 renders a software sprite instead. The GD542x can't do a hardware
sprite in true colour, hence `RGBFF_B8G8R8` appears here. From V41 (2.4.0) the
`EnableSoftSprite` function supersedes this for finer decisions; its default
implementation just tests the argument against this mask.

## Mode limit arrays

All five are indexed by **mode type** (`PLANAR`, `CHUNKY`, `HICOLOR`, `TRUECOLOR`,
`TRUEALPHA` — `MAXMODES` entries), **not** by `RGBFTYPE`. This is a common source of
bugs; see `settings.h`.

- **`MaxHorValue[]` / `MaxVerValue[]`** — largest values the timing registers accept.
  These cap register contents like `CRTC_HorizontalTotal`, and the preferences program
  uses them to limit what the user can enter.
- **`MaxHorResolution[]` / `MaxVerResolution[]`** — largest on-screen bitmap width and
  height the chip can address. May exceed the visible screen size, since a small screen
  can pan over a large bitmap; these limit things like `CRTC_RowOffset`.
- **`PixelClockCount[]`** — how many distinct pixel clocks are available per mode type.
  Set by the card driver when the clock generator is external, by the chip driver when
  it is internal; the count may depend on `BIF_OVERCLOCK`.

## Flags — hardware capability bits (0–15)

| Bit | Meaning |
|---|---|
| `BIB_HARDWARESPRITE` | Board has a hardware sprite; the four `SetSprite*` pointers must be installed. |
| `BIB_NOMEMORYMODEMIX` | Obsolete, unused by rtg.library. |
| `BIB_NEEDSALIGNMENT` | Reserved — do not set. Overload the allocator instead. |
| `BIB_CACHEMODECHANGE` | Permit upgrading cache-inhibited board memory to non-serialised (040) / imprecise (060). Requires valid `MemorySpaceBase`/`MemorySpaceSize`. This is an optimisation only — the CPU libraries already set up correct caching — and only safe when the memory range contains no memory-mapped registers. Users can disable it with the `DoNoSetMMU` environment variable. |
| `BIB_VBLANKINTERRUPT` | Board can raise a hardware interrupt; `SetInterrupt` must be installed. The `HardInterrupt` structure in `BoardInfo` is pre-filled except for `is_Code`. Continuous or one-shot are both fine — P96 re-enables as needed. |
| `BIB_HASSPRITEBUFFER` | The driver has reserved two buffers of `MAXSPRITEWIDTH*MAXSPRITEHEIGHT*4` bytes in video RAM and pointed `MouseSaveBuffer` (backing store) and `MouseImageBuffer` (sprite converted to screen format) at them. |
| `BIB_VGASCREENSPLIT` | Board can split the screen (typically the VGA line-compare register), enabling screen dragging via `SetSplitPosition`. New in V45 (3.0). |
| `BIB_DBLCLOCKHALFSPRITEX` | Sprite X position is halved on double-clocked modes — i.e. sprite X follows the undoubled clock. |
| `BIB_DBLSCANDBLSPRITEY` | Sprite Y in the registers counts single lines even when scan-doubling is on (typical when the RAMDAC, not the VGA core, generates the sprite). |
| `BIB_ILACEHALFSPRITEY` | Sprite Y counts progressive lines regardless of interlace. |
| `BIB_ILACEDBLROWOFFSET` | Row offset computed between lines of the same field in interlace. Only Tseng parts do this; effectively obsolete since rtg.library doesn't use the bit and row offset is the chip driver's business anyway. |
| `BIB_INTERNALMODESONLY` | Don't add user-defined or P96-generated modes to the display database. For chips that can't produce arbitrary timings or that take timings from an external source (UAE, some FPGA boards). |
| `BIB_FLICKERFIXER` | Board has a flicker fixer, exposed as a special feature (e.g. Picasso IV). |
| `BIB_VIDEOCAPTURE` | Board can capture external video into memory, exposed as a special feature. |
| `BIB_VIDEOWINDOW` | Board can overlay a memory region — video overlay / PIP, possibly in YUV 4:2:2 or 4:2:0. |
| `BIB_BLITTER` | Chip has 2D acceleration. `WaitBlitter` plus some subset of the 2D functions must be installed. Also causes P96 to keep off-screen bitmaps in board RAM so the blitter can reach them. |

Two more capability bits live in the upper range:

| Bit | Meaning |
|---|---|
| `BIB_PALETTESWITCH` (27) | Board supports two palettes, switching mid-screen at the split position. Palette 1 occupies CLUT indices 0–255 (top of screen), palette 2 indices 256–511 (below the split), which lets two chunky/planar screens coexist without colour clashes. `SetColorArray` must then accept `startindex` values up to 511. |
| `BIB_DACSWITCH` (28) | Board can switch DAC mode mid-screen, so a split screen can show two different RGB formats. Requires `GetCompatibleDACFormats` and `CoerceMode`. |

## Flags — bits set by rtg.library and Tool Types (16–31)

These are **inputs to the driver**, not claims about it.

| Bit | Tool Type | Meaning |
|---|---|---|
| `BIB_HIRESSPRITE` | — | Sprite is 64 pixels wide (32 when clear). Square, 4 colours, one transparent, possibly one inverting. Follows the system sprite flags / AGA Pointer Prefs. |
| `BIB_BIGSPRITE` | `BIGSPRITE` | Stretch the sprite 2× in both axes. Mutually exclusive with `BIB_HIRESSPRITE`. |
| `BIB_BORDEROVERRIDE` | set when `BORDERBLANK` present | Take border blanking from `BIF_BORDERBLANK` rather than from the graphics.library ViewPort. |
| `BIB_BORDERBLANK` | `BORDERBLANK` | Blank the border instead of showing overscan/background. The already-resolved value reaches you as the `border` argument of `SetGC`. |
| `BIB_INDISPLAYCHAIN` | `DISPLAYCHAIN` | Board has a VGA pass-through switch with another signal on its input, so P96 must switch it. Clear this bit if there is no switch — then `SetSwitch` can be a bare `rts`. |
| `BIB_QUIET` | `QUIET` | Suppress diagnostic output. Unused by rtg.library itself, honoured by the Monitor executable. |
| `BIB_NOMASKBLITS` (= `BIB_IGNOREMASK`) | `IGNOREMASK` | Blits may ignore the RastPort Mask. Speeds up scrolling in editors and the console, where faithful mask emulation on VGA hardware is expensive and rarely worth it. |
| `BIB_NOP2CBLITS` (= `BIB_NOC2PBLITS`) | `NOPLANAR2CHUNKYBLITS` | Use the CPU for planar→chunky. Handled inside rtg.library; drivers can ignore it. |
| `BIB_NOBLITTER` | `NOBLITTER` | Disable all acceleration. Handled inside rtg.library; drivers can ignore it. Very useful for bisecting blitter bugs. |
| `BIB_SYSTEM2SCREENBLITS` | `SYSTEM2SCREENBLITS` | Permit CPU-sourced blits straight into screen memory (handy for colour expansion). Off by default because some systems — notably certain A2000s — lose transfers when the board stretches the bus cycle. |
| `BIB_GRANTDIRECTACCESS` | `GRANTDIRECTACCESS` | All advertised `RGBFormats` must be simultaneously accessible without `SetMemoryMode`. If apertures can't coexist, `GetCompatibleFormats` must report only the ones that can. A driver may also set this bit itself to advertise that its formats always coexist. |
| `BIB_OVERCLOCK` | `OVERCLOCK` | Offer pixel clocks beyond the rated maximum (the Cirrus drivers allow +10 MHz). |

## Driver-private fields

`ChipFlags` (UWORD), `CardFlags` (ULONG), `ChipData[16]`, `CardData[16]` — never
touched by `rtg.library`. This is the *only* legitimate place for per-board state,
because a single driver image can serve several boards. The Cirrus chip driver aliases
them for readability:

```
gbi_CurrentMemoryMode  EQU gbi_ChipData+0*4
gbi_SpriteBank         EQU gbi_ChipData+1*4
gbi_PixelPanning       EQU gbi_ChipData+2*4
gbi_DACModes           EQU gbi_ChipData+11*4
```

`MoniSwitch` (UWORD) is also reserved for the card driver, conventionally to cache the
video switch / board control register state so `SetSwitch` doesn't toggle needlessly.

## Who fills in what

**`FindCard`** — `MemoryBase`, `MemorySize`, `MemorySpaceBase`, `MemorySpaceSize`,
`RegisterBase`, `MemoryIOBase`, optionally `MaxPlanarMemory`.

**`InitCard`, before `InitChip`** — `BoardType`, `PaletteChipType`, `ChipFlags`,
`HardInterrupt.is_Code` + `AddIntServer` + `BIB_VBLANKINTERRUPT` + `SetInterrupt`,
`PixelClockCount[]` when the clock generator is on the card.

**`InitChip`** — `GraphicsControllerType`, `Flags` (chip capabilities), `RGBFormats`,
`SoftSpriteFlags`, `MaxHorValue[]`, `MaxVerValue[]`, `MaxHorResolution[]`,
`MaxVerResolution[]`, `MaxBMWidth`, `MaxBMHeight`, and every chip-level function
pointer. It also puts the chip into a known state (typically something like 640×480×8).

**`InitCard`, after `InitChip`** — `BoardName`, overrides of any chip default the board
wiring invalidates (swapped colour lines, different RAM layout), card-specific function
pointers, and Tool Type–driven adjustments.

The remaining `BoardInfo` members are dynamic state owned by `rtg.library`. Read the
documented ones (`ModeInfo`, `RGBFormat`, `XOffset`, `YOffset`, `Depth`, `Border`,
`CLUT`, `Mouse*`, `YSplit`, `MemoryClock`) but do not modify them except where a
function's contract explicitly says to.
