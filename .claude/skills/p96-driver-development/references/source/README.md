# Bundled P96 source material

Verbatim files from the official Picasso96 development archives, **version 3.6.0**:

- `P96CardDevelop.lha` — "P96 Driver Development Files"
- `P96Develop.lha` — "P96 Development Files"

Author: Jens Schönfeld (jens@icomp.de). Uploaded by Thomas Richter
(thomas.richter@alumni.tu-berlin.de). `libraries/Picasso96.h` and `Picasso96.i` carry
their own notice: © 1996–98 Alexander Kneer & Tobias Abt.

Both archives are distributed under **CC-BY 4.0** — freely redistributable with correct
attribution. <https://creativecommons.org/licenses/by/4.0/>

Upstream documentation, and the place to check for newer versions:

- <http://wiki.icomp.de/wiki/P96_Driver_Development>
- <https://wiki.icomp.de/wiki/P96>

## Modification note

The only change made to these files is a character-encoding conversion from
ISO-8859-1 to UTF-8, so that the German comments in `settings.h` and the author's name
render correctly. No code, comment, or whitespace has been altered.

## Manifest

### `include/` — the private driver API

| File | Contents |
|---|---|
| `boardinfo.h` | **The primary reference.** `struct BoardInfo` with every function pointer and its register annotations; `BIB_`/`BIF_` flags; `BTYPE`, `PCTYPE`, `GCTYPE` enums; `Template`, `Pattern`, `Line`, `CLUTEntry`, `ColorIndexMapping`, `BitMapExtra`, `SpecialFeature`, `GfxMemChunk`, `CardBase`, `ChipBase`; `FA_*`, `ABMA_*`, `GBMA_*` tags; DPMS levels; sprite size constants. |
| `boardinfo.i` | The same for 68k assembler — `gbi_*` offsets, `ENUM`/`EITEM` type lists, structure definitions. |
| `settings.h` | `struct ModeInfo` and its `GMF_*` flags; the `PLANAR`/`CHUNKY`/`HICOLOR`/`TRUECOLOR`/`TRUEALPHA` mode types and `MAXMODES`; `Settings`, `Resolution`, `LibResolution`, `P96MonitorInfo`. Some comments are in German. |
| `settings.i` | Assembler equivalent. |
| `macros.i` | `CALL`, `PUSH`/`POP`, `TOP`, `DELAY`, `REPEAT`. |
| `libraries/Picasso96.h` | `RGBFTYPE` / `RGBFF_*` pixel formats, `struct RenderInfo`, and the public P96 API types. |
| `libraries/Picasso96.i` | Assembler equivalent. |
| `clib/Picasso96_chip_protos.h` | The chip driver's single prototype, `BOOL InitChip(struct BoardInfo *bi)`. |

### `examples/` — complete driver sources

| File | Contents |
|---|---|
| `PiccoloSD64.card.asm` | A complete card driver (640 lines) for the Piccolo SD64: Zorro board discovery and claiming, chip driver loading, VBlank interrupt server, RAM sizing, and card-level overrides for swapped red/blue lines. |
| `CirrusGD5434.chip.asm` | A complete chip driver (5571 lines) for the Cirrus Logic GD5434: full `InitChip`, CRTC timing generation, DAC, palette, hardware sprite in six variants, and a full blitter implementation. |
| `CirrusGD5434.i` | Cirrus/VGA register names, index/data access macros, and the reserved video RAM layout. |
| `macros.i` | Same general-purpose macros as above (the HardWare directory carries its own copy). |

Not bundled here (available in the original `P96Develop.lha` if needed): the public
`Picasso96API.library` autodocs and example *application* programs — `BestModeID`,
`ModeList`, `OpenScreen`, `OpenPIP`, `P96CheckBoards`, `RequestModeID`,
`WriteTrueColorData` — which use the public API rather than the driver API this skill
covers. `P96CheckBoards` in particular is a handy on-target sanity check once a driver
loads.

## External reference drivers (not bundled)

Three actively maintained C drivers for modern hardware, surveyed in
`../real-world-drivers.md`. Not included here — clone them if you need the full sources.

| Driver | Repository | Licence |
|---|---|---|
| ZZ9000.card | <https://github.com/BlitterStudio/zz9000-drivers> (`rtg/`) | see repo |
| VideoCore.card | <https://github.com/michalsc/VideoCore.card> | see repo |
| mntgfx.card | <https://github.com/mntmn/amiga2000-gfxcard> (`drivers/gfx`, `drivers/gfx_vbcc`) | see repo |

Each ships its own copy of `boardinfo.h`, and they do not agree with each other or with
the P96 3.6.0 copy bundled above. Diff before porting.

## Library binaries

Not bundled (they are not CC-BY), but invaluable when the documentation is ambiguous:
`rtg.library` itself. The version used to settle the `SetPanning` register question was
**43.760 (18.12.2025)**, which ships with **P96 3.6.2** — one release newer than the
3.6.0 developer archive whose headers are bundled above. The computed `BoardInfo`
offsets matched that binary exactly, so the structure is unchanged across those two
releases. See `../verifying.md` for the method.
