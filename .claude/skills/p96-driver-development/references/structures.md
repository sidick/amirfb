# Structures and enums

A map of the data types a driver touches. **For exact offsets, sizes and the complete
enum lists, read `source/include/boardinfo.h` / `boardinfo.i`,
`source/include/settings.h` / `settings.i`, and
`source/include/libraries/Picasso96.h` / `Picasso96.i`.** The assembler offset names
(`gbi_*`, `tmp_*`, `pat_*`, `lin_*`, `bme_*`, `cim_*`) come from the `.i` files.

## Contents

- [struct BoardInfo](#struct-boardinfo)
- [struct ModeInfo](#struct-modeinfo)
- [struct RenderInfo](#struct-renderinfo)
- [struct Template / Pattern / Line](#struct-template--pattern--line)
- [struct ColorIndexMapping / CLUTEntry](#struct-colorindexmapping--clutentry)
- [struct BitMapExtra](#struct-bitmapextra)
- [struct CardBase / ChipBase](#struct-cardbase--chipbase)
- [RGBFTYPE and the mode types](#rgbftype-and-the-mode-types)
- [BTYPE, GCTYPE, PCTYPE](#btype-gctype-pctype)
- [Constants worth knowing](#constants-worth-knowing)

---

## struct BoardInfo

One per board, shared by the card and chip driver. Roughly in layout order:

**Hardware pointers and sizes** — `RegisterBase`, `MemoryBase`, `MemoryIOBase`,
`MemorySize`, `BoardName`, `VBIName[32]`.

**System library bases you must use instead of your own** — `CardBase`, `ChipBase`,
`ExecBase`, `UtilBase`.

**System objects** — `HardInterrupt`, `SoftInterrupt` (both `struct Interrupt`),
`BoardLock` (`struct SignalSemaphore`), `ResolutionsList`.

**Identification and capability** — `BoardType`, `PaletteChipType`,
`GraphicsControllerType`, `MoniSwitch`, `BitsPerCannon`, `Flags`, `SoftSpriteFlags`,
`ChipFlags`, `CardFlags`, `BoardNum` (set by rtg.library), `RGBFormats`.

**Mode limits** — `MaxHorValue[MAXMODES]`, `MaxVerValue[MAXMODES]`,
`MaxHorResolution[MAXMODES]`, `MaxVerResolution[MAXMODES]`, `MaxMemorySize`,
`MaxChunkSize`, `MemoryClock`, `PixelClockCount[MAXMODES]`.

**Function pointers** — the large block described in `functions-core.md` and
`functions-blitter.md`, each accelerated entry paired with its `...Default`. A few
present in the header but not in the wiki documentation: `ScrollPlanar`,
`UpdatePlanar`, `WriteYUVRect` (all with `...Default` twins), `GetVBeamPos`,
`AllocBitMap`, `FreeBitMap`, `GetBitMapAttr` (with `ABMA_*` / `GBMA_*` tags).

**Current display state, owned by rtg.library** — `ModeInfo`, `RGBFormat`, `XOffset`,
`YOffset`, `Depth`, `ClearMask`, `Border`, `Mask`, `CLUT[256]`, `ViewPort`,
`VisibleBitMap`, `BitMapExtra`, `BitMapList`, `MemList`.

**Sprite state** — `MouseX`, `MouseY`, `MouseWidth`, `MouseHeight`, `MouseXOffset`,
`MouseYOffset`, `MouseImage`, `MousePens[4]`, `MouseRect`, `MouseChunky`,
`MouseRendered`, `MouseSaveBuffer`, `MouseImageBuffer`, `HostMouseImage`.

**Driver-private** — `ChipData[16]`, `CardData[16]`.

**Later additions** — `MemorySpaceBase`, `MemorySpaceSize`, `DoubleBufferList`,
`SyncTime`, `SyncPeriod`, `SoftVBlankPort` (P96 fakes a VBlank when the board has no
interrupt), `WaitQ`, `EssentialFormats`, `backViewPort`/`backBitMap`/`backExtra`,
`YSplit`, `MaxPlanarMemory`, `MaxBMWidth`, `MaxBMHeight`, `SecondaryCLUT[256]`,
`RGBFormatBack`, `RGBFormatSprite`, `spriteExtra`, `MonitorWidth`/`MonitorHeight` (mm),
`DisplayMemory`.

Anything not documented as yours is dynamic state for `rtg.library` — read the
documented parts, don't write them.

## struct ModeInfo

Defined in `settings.h`. Describes one display mode; `SetGC` turns it into CRTC
programming.

```
Node, OpenCount, Active
Width, Height, Depth, Flags
HorTotal, HorBlankSize, HorSyncStart, HorSyncSize
HorSyncSkew, HorEnableSkew          /* both effectively obsolete */
VerTotal, VerBlankSize, VerSyncStart, VerSyncSize
pll1.Clock / pll1.Numerator         /* union: Tseng clock number vs Cirrus PLL */
pll2.ClockDivide / pll2.Denominator
PixelClock                          /* Hz */
```

Note the timing model: `HorTotal` and `VerTotal` set the overall frame, `*BlankSize` the
border, `*SyncStart` the picture position, `*SyncSize` the sync pulse width. Filling
`pll1`/`pll2`/`PixelClock` is `ResolvePixelClock`'s job; consuming them is `SetClock`'s.

`Flags` bits: `GMF_DOUBLECLOCK`, `GMF_INTERLACE`, `GMF_DOUBLESCAN`, `GMF_HPOLARITY`,
`GMF_VPOLARITY`, `GMF_COMPATVIDEO`, `GMF_DOUBLEVERTICAL`, `GMF_ALWAYSBORDER` (the last
is MoniTool-only).

## struct RenderInfo

From `libraries/Picasso96.h` — the universal "here is a rectangular pixel buffer"
descriptor passed to every blitter function:

```
APTR     Memory;        /* already mapped into the aperture correct for RGBFormat */
WORD     BytesPerRow;
WORD     pad;
RGBFTYPE RGBFormat;
```

Blitter functions receive the format separately in `d7` and **should use that argument,
not `ri->RGBFormat`** — the specs are explicit about this.

## struct Template / Pattern / Line

See `functions-blitter.md` for the field semantics. Definitions in `boardinfo.h`.

- `Template`: `Memory`, `BytesPerRow`, `XOffset` (0–15), `DrawMode`, `FgPen`, `BgPen`
- `Pattern`: `Memory`, `XOffset`, `YOffset`, `FgPen`, `BgPen`, `Size` (height exponent;
  width is always 16), `DrawMode`
- `Line`: `X`, `Y`, `Length`, `dX`, `dY`, `sDelta`, `lDelta`, `twoSDminusLD`,
  `LinePtrn`, `PatternShift`, `FgPen`, `BgPen`, `Horizontal`, `DrawMode`, `pad`,
  `Xorigin`, `Yorigin`

## struct ColorIndexMapping / CLUTEntry

```
struct CLUTEntry         { UBYTE Red, Green, Blue; };       /* always 8-bit, 0..255 */
struct ColorIndexMapping { ULONG ColorMask; ULONG Colors[256]; };
```

`bi->CLUT[256]` and `bi->SecondaryCLUT[256]` are arrays of `CLUTEntry` — three bytes
each, so index `n` is at byte offset `3*n`. `SetColorArray` scales these to
`BitsPerCannon`.

## struct BitMapExtra

P96's association between a `struct BitMap` and video RAM, created when a bitmap moves
onto the board: `BoardNode`, `HashChain`, `Match`, `BitMap`, `BoardInfo`, `MemChunk`,
`RenderInfo`, `Width`, `Height`, `Flags`.

The `RenderInfo` inside it points into the aperture appropriate for its format, which
may differ from the raw allocation address.

Flags: `BMEF_ONBOARD`, `BMEF_SPECIAL`, `BMEF_LOCKED` (do not evict), `BMEF_VISIBLE`,
`BMEF_DISPLAYABLE`, `BMEF_SPRITESAVED`, `BMEF_CHECKSPRITE`, `BMEF_INUSE`.

Drivers mostly don't need this, but it explains the memory-migration behaviour behind
`AllocCardMem`'s `force`/`system` flags.

## struct CardBase / ChipBase

Your own library bases — a `struct Library` plus `Flags`, `pad`, `ExecBase`, `SegList`,
and for `CardBase` also `ExpansionBase` and `Name`. Extend them with your own fields if
you need per-*driver* (not per-*board*) state; per-board state must go in
`CardData`/`ChipData`.

## RGBFTYPE and the mode types

Two different indexing schemes coexist, and mixing them up is a classic bug.

**`RGBFTYPE`** (from `libraries/Picasso96.h`) enumerates concrete pixel layouts:
`RGBFB_NONE` (aliased `RGBFB_PLANAR`), `RGBFB_CLUT` (aliased `RGBFB_CHUNKY`),
`RGBFB_R8G8B8`, `RGBFB_B8G8R8`, `RGBFB_R5G6B5PC`, `RGBFB_R5G5B5PC`, `RGBFB_A8R8G8B8`,
`RGBFB_A8B8G8R8`, `RGBFB_R8G8B8A8`, `RGBFB_B8G8R8A8`, `RGBFB_R5G6B5`, `RGBFB_R5G5B5`,
`RGBFB_B5G6R5PC`, `RGBFB_B5G5R5PC`, then the YUV formats
(`RGBFB_YUV422CGX`, `RGBFB_YUV411`, `RGBFB_YUV411PC`, `RGBFB_YUV422`, `RGBFB_YUV422PC`,
`RGBFB_YUV422PA`, `RGBFB_YUV422PAPC`) which are for hardware overlay windows only.

`RGBFF_x = 1 << RGBFB_x`. Convenience masks: `RGBFF_HICOLOR`, `RGBFF_TRUECOLOR`,
`RGBFF_TRUEALPHA`. The `PC` suffix means PC byte order (the 16-bit words are stored
byte-swapped relative to the plain form) — this is what drives the aperture-swapping
that `GetCompatibleFormats` and `CalculateMemory` deal with.

**Mode types** (from `settings.h`) are the coarse buckets: `PLANAR`, `CHUNKY`,
`HICOLOR`, `TRUECOLOR`, `TRUEALPHA`, `MAXMODES`.

Rule of thumb: **function arguments in `d7` are `RGBFTYPE`; the `MAXMODES`-sized arrays
in BoardInfo are indexed by mode type.** The Cirrus driver's `InitChip` shows the array
form (`gbi_MaxHorValue+HICOLOR*2(a2)`), while its `CalculateBytesPerRow` shows the
`RGBFTYPE` form (a 21-entry jump table indexed by `d7`).

## BTYPE, GCTYPE, PCTYPE

Three parallel enums in `boardinfo.h`.

- **`BTYPE`** names the board: `BT_NoBoard`, `BT_oMniBus`, `BT_Graffity`,
  `BT_CyberVision`, `BT_Domino`, `BT_Merlin`, `BT_PicassoII`, `BT_Piccolo`,
  `BT_RetinaBLT`, `BT_Spectrum`, `BT_PicassoIV`, `BT_PiccoloSD64`, `BT_A2410`,
  `BT_Pixel64`, `BT_uaegfx`, `BT_CVision3D`, `BT_Altais`, `BT_Prometheus`,
  `BT_Mediator`, `BT_powerfb`, `BT_powerpci`, `BT_CVisionPPC`, `BT_GREX`, …
  `BT_MNT_VA2000`, `BT_MNT_ZZ9000`, `BT_RetinaZ2`, `BT_Visiona`, `BT_GVP110`,
  `BT_GBAPII`, `BT_RainbowII`, `BT_Voodoo`, `BT_Matrox`, `BT_S3Virge`, `BT_IndiECS`,
  `BT_RageXL`, `BT_Radeon`, `BT_PiStorm`.
- **`GCTYPE`** names the graphics controller: `GCT_ET4000`, `GCT_ETW32`,
  `GCT_CirrusGD542x`, `GCT_NCR77C32BLT`, `GCT_CirrusGD5446`, `GCT_CirrusGD5434`,
  `GCT_S3Trio64`, `GCT_TI34010`, `GCT_S3ViRGE`, `GCT_3dfxVoodoo`, `GCT_TIPermedia2`,
  `GCT_ATIRV100`, `GCT_MNT_VA2000`, `GCT_MNT_ZZ9000`, `GCT_NCR77C22E`, `GCT_IMSG300`,
  `GCT_IMSG364`, `GCT_Matrox`, `GCT_IndiECS`, `GCT_RageXL`, `GCT_Radeon`,
  `GCT_PiStorm`, …
- **`PCTYPE`** names the RAMDAC: `PCT_S11483`, `PCT_S15025`, `PCT_CirrusGD542x`,
  `PCT_Domino`, `PCT_BT482`, `PCT_Music`, `PCT_ICS5300`, `PCT_CirrusGD5446`,
  `PCT_CirrusGD5434`, `PCT_S3Trio64`, `PCT_S3ViRGE`, `PCT_3dfxVoodoo`,
  `PCT_TIPermedia2`, `PCT_ATIRV100`, `PCT_MNT_VA2000`, `PCT_MNT_ZZ9000`,
  `PCT_ATT_20C492`, `PCT_IMSG300`, `PCT_IMSG364`, `PCT_BT458`, `PCT_ADV7120`, …

Read the header for the authoritative, complete lists — they are append-only and
position matters. New identifiers are allocated by iComp / the P96 team; do not invent
your own value or reuse someone else's board type, because `rtg.library` enables
board-specific workarounds based on `BoardType`.

The presence of `BT_uaegfx`, `BT_MNT_ZZ9000`, `BT_Visiona` and `BT_PiStorm` in the list
is a useful hint: virtual and FPGA boards are first-class citizens here, and
`BIB_INTERNALMODESONLY` exists partly for them.

## Constants worth knowing

```
MAXSPRITEWIDTH   32          /* sprite buffer sizing: W * H * 4 bytes */
MAXSPRITEHEIGHT  48
MAXMODES          5          /* PLANAR, CHUNKY, HICOLOR, TRUECOLOR, TRUEALPHA */
DPMS_ON / DPMS_STANDBY / DPMS_SUSPEND / DPMS_OFF
SFT_FLICKERFIXER / SFT_VIDEOCAPTURE / SFT_VIDEOWINDOW / SFT_MEMORYWINDOW
DI_P96_INVALID 0x1000, DI_P96_MONITOOL 0x2000, DI_P96_COERCED 0x4000
```
