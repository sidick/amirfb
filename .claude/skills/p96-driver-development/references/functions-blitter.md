# 2D acceleration functions

Every function here is **optional**. `rtg.library` always has a CPU implementation, and
each accelerated function has a `...Default` twin in `BoardInfo` you can call for any
parameter combination your hardware can't handle. The only function that is mandatory
once you set `BIF_BLITTER` is `WaitBlitter`.

This is the right design to lean on. Accelerate the common cases, tail-call the default
for the rest, and you get a correct driver at every stage of development.

`a0` is always `struct BoardInfo *`. `d0`/`d1`/`a0`/`a1` are scratch unless stated.

## Contents

- [WaitBlitter](#waitblitter)
- [FillRect](#fillrect)
- [InvertRect](#invertrect)
- [BlitRect](#blitrect)
- [BlitRectNoMaskComplete](#blitrectnomaskcomplete)
- [BlitTemplate](#blittemplate)
- [BlitPattern](#blitpattern)
- [BlitPlanar2Chunky](#blitplanar2chunky)
- [BlitPlanar2Direct](#blitplanar2direct)
- [DrawLine](#drawline)
- [The Mask argument](#the-mask-argument)
- [Minterm encoding](#minterm-encoding)

---

## WaitBlitter

`bi(a0)`

Wait for all pending accelerated operations to finish. Required whenever acceleration
is in use.

Worth noting from the bundled Cirrus driver: it installs a *different* WaitBlitter
implementation on 68030 than on 040/060, chosen at `InitChip` time by testing
`AttnFlags`. Bus behaviour around status polling differs enough between CPUs to matter.

## FillRect

`bi(a0)`, `ri(a1)`, `X.w(d0)`, `Y.w(d1)`, `Width.w(d2)`, `Height.w(d3)`, `Pen.l(d4)`,
`Mask.b(d5)`, `RGBFormat.l(d7)`

Fill a rectangle in video RAM with a solid colour. `Pen` is 8-bit for chunky, or 16/24/32
bits for direct-colour formats. Fall back: `FillRectDefault`.

## InvertRect

`bi(a0)`, `ri(a1)`, `X.w(d0)`, `Y.w(d1)`, `Width.w(d2)`, `Height.w(d3)`, `Mask.l(d4)`,
`RGBFormat.l(d7)`

Invert a rectangle. P96 uses it for some parameter combinations of `BltBitMap()`,
`BltPattern()` and `BltTemplate()`. Fall back: `InvertRectDefault`.

## BlitRect

`bi(a0)`, `ri(a1)`, `SrcX.w(d0)`, `SrcY.w(d1)`, `DstX.w(d2)`, `DstY.w(d3)`,
`SizeX.w(d4)`, `SizeY.w(d5)`, `Mask.b(d6)`, `RGBFormat.l(d7)`

Copy a rectangle within one video RAM region. **Source and destination may overlap** —
handle the copy direction so the result is correct either way. P96 uses this for some
`BltBitMap()` cases. Fall back: `BlitRectDefault`.

## BlitRectNoMaskComplete

`bi(a0)`, `sri(a1)`, `dri(a2)`, `SrcX.w(d0)`, `SrcY.w(d1)`, `DstX.w(d2)`, `DstY.w(d3)`,
`SizeX.w(d4)`, `SizeY.w(d5)`, `OpCode.b(d6)`, `RGBFormat.l(d7)`

Copy between two *separate* video RAM regions (separate RenderInfos) applying the
4-bit minterm in `d6`. No mask. P96 uses it for some `BltMaskBitMap()` cases and to
move bitmaps around in video RAM as part of its memory management — so this one is
worth accelerating early even if you skip other primitives. Fall back:
`BlitRectNoMaskCompleteDefault`.

## BlitTemplate

`bi(a0)`, `ri(a1)`, `template(a2)`, `X.w(d0)`, `Y.w(d1)`, `Width.w(d2)`, `Height.w(d3)`,
`Mask.b(d4)`, `RGBFormat.l(d7)`

Colour-expand a 1-bitplane source into video RAM — this is what text rendering and
`AreaFill` go through, so it is usually the highest-value acceleration after
`FillRect`/`BlitRect`.

`struct Template` (see `boardinfo.h`): `Memory` (need not be in video RAM),
`BytesPerRow`, `XOffset` (0–15, pixel offset into what is logically one long strip),
`DrawMode` (RastPort encoding — JAM1/JAM2/COMPLEMENT/INVERSVID), `FgPen`, `BgPen`.

You will likely need to stage the template into video RAM first unless
`BIB_SYSTEM2SCREENBLITS` is set. Fall back: `BlitTemplateDefault`.

## BlitPattern

`bi(a0)`, `ri(a1)`, `pattern(a2)`, `X.w(d0)`, `Y.w(d1)`, `Width.w(d2)`, `Height.w(d3)`,
`Mask.w(d4)`, `RGBFormat.l(d7)`

Tile a 1-bitplane pattern across a rectangle.

`struct Pattern`: `Memory`, `XOffset`/`YOffset` (the pattern is shifted left/up by these
to decide which pixel lands at the rectangle's origin), `FgPen`, `BgPen`, `Size`,
`DrawMode`. **The pattern is always 16 pixels (one word) wide and `1 << Size` lines
high** — `Size` is an exponent, not a pixel count.

Only used for single-colour patterns (`AreaPtSz` positive); multi-colour patterns go
through the CPU or through combinations of other primitives. Fall back:
`BlitPatternDefault`.

## BlitPlanar2Chunky

`bi(a0)`, `bm(a1)` = `struct BitMap *`, `ri(a2)`, `SrcX.w(d0)`, `SrcY.w(d1)`,
`DstX.w(d2)`, `DstY.w(d3)`, `SizeX.w(d4)`, `SizeY.w(d5)`, `MinTerm.b(d6)`, `Mask.b(d7)`

Convert a planar bitmap — which may live **anywhere** in the 68k map, not necessarily
video RAM — into a chunky video RAM region.

Two plane-pointer sentinels you must honour: a plane pointer of `0x00000000` means that
plane reads as all zeros; `0xFFFFFFFF` means all ones.

`MinTerm` uses Amiga blitter minterm encoding; `Mask` selects which *logical planes of
the destination* are affected. You will probably need to copy the planar source into
video RAM before the chip can convert it. Fall back: `BlitPlanar2ChunkyDefault`.

Note `d7` here is a **Mask byte, not an RGBFormat** — unlike almost every other
function. Same for `BlitPlanar2Direct`.

## BlitPlanar2Direct

`bi(a0)`, `bm(a1)`, `ri(a2)`, `cim(a3)` = `struct ColorIndexMapping *`, `SrcX.w(d0)`,
`SrcY.w(d1)`, `DstX.w(d2)`, `DstY.w(d3)`, `SizeX.w(d4)`, `SizeY.w(d5)`, `MinTerm.b(d6)`,
`Mask.b(d7)`

Same as above but into a direct-colour (15–32 bit) destination, so pen values must be
looked up. Same plane-pointer sentinels. Fall back: `BlitPlanar2DirectDefault`.

`struct ColorIndexMapping`: `ColorMask` marks which destination bits carry colour
(zero bits are unused or opacity), and `Colors[256]` holds one longword per pen. The
colour value is right-padded into the longword, and **the byte order is not what the
format name suggests** for the 24-bit formats:

| RGBFormat | Longword layout (MSB→LSB) |
|---|---|
| `RGBFB_A8B8G8R8` | `00000000 bbbbbbbb gggggggg rrrrrrrr` |
| `RGBFB_R8G8B8` | `00000000 bbbbbbbb gggggggg rrrrrrrr` (yes, same — not a typo) |
| `RGBFB_A8R8G8B8` | `00000000 rrrrrrrr gggggggg bbbbbbbb` |
| `RGBFB_B8G8R8` | `00000000 rrrrrrrr gggggggg bbbbbbbb` (also not a typo) |
| `RGBFB_R8G8B8A8` | `rrrrrrrr gggggggg bbbbbbbb 00000000` |
| `RGBFB_B8G8R8A8` | `bbbbbbbb gggggggg rrrrrrrr 00000000` |
| `RGBFB_R5G6B5PC` | `00000000 00000000 gggbbbbb rrrrrggg` |
| `RGBFB_R5G5B5PC` | `00000000 00000000 gggbbbbb 0rrrrrgg` |
| `RGBFB_R5G6B5` | `00000000 00000000 rrrrrggg gggbbbbb` |
| `RGBFB_R5G5B5` | `00000000 00000000 0rrrrrgg gggbbbbb` |
| `RGBFB_B5G6R5PC` | `00000000 00000000 gggrrrrr bbbbbggg` |
| `RGBFB_B5G5R5PC` | `00000000 00000000 gggrrrrr 0bbbbbgg` |

Only a subset of minterms reaches the driver; the rest P96 handles itself. `B` is the
planar source pixel value, `CIM` the colour map, `C` the existing destination, `¬`
inverts only the colour-carrying bits (the 15-bit stencil bit and the 32-bit alpha are
untouched; applied to `B` it inverts only bits included in `Mask`):

| MinTerm | Destination becomes |
|---|---|
| 0 | `CIM[0]` |
| 3 | `CIM[¬B]` |
| 5 | `¬C` |
| 10 | `C` (untouched) |
| 12 | `CIM[B]` |
| 15 | `CIM[¬0]` |

## DrawLine

`bi(a0)`, `ri(a1)`, `line(a2)` = `struct Line *`, `Mask.b(d0)`, `RGBFormat.l(d7)`

Draw one line **segment**. Lines get clipped at window boundaries, so a single logical
line arrives as several segments — and the `Line` structure carries information about
both the whole line and the current segment so that a partially obscured line still
joins up perfectly when the obscuring window moves away. Getting this wrong produces
lines with visible kinks after a window move.

`struct Line` fields:

| Field | Meaning |
|---|---|
| `X`, `Y` | Start of **this segment**, relative to the RenderInfo origin |
| `Length` | Segment length in pixels — also the segment's extent along the major axis |
| `dX`, `dY` | End minus start of the **entire line**, not the segment |
| `lDelta`, `sDelta` | The larger and smaller of `dX`/`dY` **with sign**: if `abs(dX) > abs(dY)` then `lDelta = dX, sDelta = dY`, else `lDelta = dY, sDelta = dX` |
| `twoSDminusLD` | The Bresenham work variable at the **start of this segment** |
| `LinePtrn` | 16-bit dash pattern; 1-bits are foreground. In JAM1 only 1-bits draw; in JAM2 0-bits draw in `BgPen` |
| `PatternShift` | Bit of the pattern to use at the segment origin (left-shift amount) |
| `FgPen`, `BgPen` | Pens |
| `Horizontal` | Non-zero → major axis is horizontal (`abs(dX) > abs(dY)`) |
| `DrawMode` | RastPort draw mode (JAM1, JAM2, COMPLEMENT, INVERSVID) |
| `Xorigin`, `Yorigin` | Start of the **entire line** |

Bresenham contract: when the work variable is negative, step only along the major axis
(direction from the sign of `lDelta`); when non-negative, step along both. Each major
step adds `2 * sDelta` to `twoSDminusLD`; each minor step additionally subtracts
`lDelta`.

The segment's extent along the minor axis is derivable:

```
sExtend = ((sDelta << 1) * (Length - 1) + lDelta + twoSDminusLD) / (lDelta << 1);
```

Fall back: `DrawLineDefault`. If the chip has no line engine, just leave the pointer at
its default — P96 initialises it to `DrawLineDefault` already. Note that P96 draws
solid horizontal and vertical lines as thin rectangles instead, so those get
accelerated via `FillRect` even without a line engine.

## The Mask argument

Throughout these functions `Mask` is a **bitplane selector**, not a stencil bitmap. It
says which logical planes of a planar or chunky destination the operation affects.
Direct-colour formats can ignore it.

If `BIB_NOMASKBLITS` (Tool Type `IGNOREMASK`) is set, you may treat the mask as
all-ones everywhere. Faithful mask emulation on VGA hardware is expensive and the
Amiga-chipset performance argument for it doesn't carry over.

## Minterm encoding

`BlitRectNoMaskComplete`, `BlitPlanar2Chunky` and `BlitPlanar2Direct` use Amiga
graphics.library minterm semantics, but only two sources are combined — roughly the
Amiga blitter's B (source) and C (destination) channels — so only 4 bits are used:

| Bit | Term |
|---|---|
| 3 | B ∧ C |
| 2 | B ∧ ¬C |
| 1 | ¬B ∧ C |
| 0 | ¬B ∧ ¬C |

Set the bits for every (source, destination) combination that should produce a set
output. A plain copy is `D ← B = (B ∧ C) ∨ (B ∧ ¬C)` = `%1100` = `0x0C` = 12.
