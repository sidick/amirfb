---
name: p96-driver-development
description: Write, port, review, or debug Picasso96 (P96) RTG graphics card and chip drivers for classic AmigaOS — the .card and .chip libraries that rtg.library loads to drive a graphics board. Use whenever the work touches struct BoardInfo, FindCard/InitCard/InitChip, the P96 driver function pointers (SetGC, SetDAC, SetPanning, SetSwitch, SetColorArray, CalculateBytesPerRow, CalculateMemory, GetCompatibleFormats, ResolvePixelClock, SetClock, SetMemoryMode, WaitVerticalSync, FillRect, BlitRect, BlitPlanar2Chunky, BlitTemplate, DrawLine, SetSprite*, SetSplitPosition), BIB_/BIF_ board flags, RGBFTYPE/RGBFF_ pixel formats, ModeInfo timings, or RenderInfo. Trigger even on casual phrasing like "write a driver for my Amiga graphics card", "add RTG support for this FPGA board", "why is my P96 screen garbled or the colours swapped", "hook up the blitter to P96", "port this UAE/ZZ9000-style gfx driver", or "what is CardData for". Covers monolithic drivers and reviewing existing driver sources.
---

# Picasso96 Driver Development

Build and debug the drivers that sit underneath P96's `rtg.library` on classic
AmigaOS (m68k). Bundled here: the complete P96 3.6.0 private include files and two
real, shipping driver sources to work from.

## What a P96 driver actually is

A P96 driver is a **standard Amiga library** (RomTag, `Open`/`Close`/`Expunge`/`Null`,
`InitTable`, seglist) with extra function vectors after the four standard ones.
`rtg.library` opens it and calls those extra vectors; everything else happens through
function pointers that the driver installs into a `struct BoardInfo`.

Drivers come in two halves, because the same VGA chip shows up on boards from
different vendors:

| Half | File | Extra LVOs | Job |
|---|---|---|---|
| Card driver | `<Name>.card` | `FindCard` at **-0x1e**, `InitCard` at **-0x24** | Find and claim the board, map memory/registers, glue logic, video switch, interrupts, board quirks |
| Chip driver | `<Name>.chip` | `InitChip` at **-0x1e** | Program the VGA chip: timings, DAC, palette, sprite, blitter |

```
BOOL FindCard(register __a0 struct BoardInfo *bi);
BOOL InitCard(register __a0 struct BoardInfo *bi, register __a1 char **ToolTypes);
BOOL InitChip(register __a0 struct BoardInfo *bi);   /* chip driver only */
```

A **monolithic driver** is legal and common for one-off hardware: put everything in
the `.card` and never open a `.chip`. Split only when you expect the same chip on
several boards. Both halves share one `BoardInfo` per board.

Drivers live in `LIBS:Picasso96/`, and the card driver is launched by a Monitor icon
whose Tool Types are handed to `InitCard`.

## Four rules that break drivers if you miss them

1. **No global or static state.** One driver image may serve several identical boards,
   and every static is then shared between them — intermittent corruption that is very
   expensive to diagnose. Per-board state goes in `bi->CardData[16]` (card driver) or
   `bi->ChipData[16]` (chip driver) — 16 longwords each, never touched by
   `rtg.library`. Also available: `bi->CardFlags` / `bi->ChipFlags`. Const tables and
   strings are not state and are fine. (Some shipping drivers do keep statics, having
   decided two boards will never appear; that is a conscious trade, not the default.)
2. **`a6` is undefined inside BoardInfo callbacks** — but *is* your library base in
   `FindCard`, `InitCard` and `InitChip`, which are ordinary library vectors. In the
   callbacks everything must come through `bi`, which is why `bi->ExecBase` and
   `bi->UtilBase` exist. To reach your own base there, store it during `InitCard`
   (`bi->CardBase = (struct CardBase *)MyBase;`) and read it back in each callback.
3. **Arguments arrive in registers, not on the stack**, and each function has its own
   register assignment (`d7` is very often the RGBFormat). Get one wrong and you get a
   plausible-looking driver that corrupts the display.
4. **`SetMemoryMode` and `SetWriteMask` must preserve every register.** They are called
   from inside blitting inner loops, and ordinary compilers clobber `d0-d1/a0-a1`. In C
   this needs an assembly wrapper — *but only if the function has a real body*. On a
   linear-framebuffer board these two (and `SetClearMask`/`SetReadPlane`) have nothing
   to do; an empty C function compiles to `rts` and satisfies the contract for free.
   Install the empty functions rather than leaving the pointers null.

## Bring-up order

Do not try to write the whole driver at once. This order isolates faults, because each
stage produces something visible on the monitor.

1. **Dumb frame buffer** — constant data + the core function set below. Screen appears,
   colours correct, panning works. Everything else falls back to CPU rendering inside
   `rtg.library`, which is slow but *correct*.

   **Your driver does not register display modes.** Modes come from
   `Devs:Picasso96Settings`, attached to the board with `Picasso96Mode` — and that
   machinery only accepts a board whose `BoardType` is on a hardcoded whitelist. Without
   it you get one unopenable placeholder per format, and the entire mode-timing vector
   group (`SetGC`, `SetPanning`, `ResolvePixelClock`, `GetPixelClock`, `SetClock`) never
   runs even though everything else appears to work. Read
   `references/mode-registration.md` before concluding a vector is broken.
2. **Hardware sprite** — `SetSprite`, `SetSpritePosition`, `SetSpriteImage`,
   `SetSpriteColor`. Until then P96 renders a software sprite for you.
3. **Blitter** — `WaitBlitter` first, then accelerate one primitive at a time. Every
   accelerated function has a `...Default` twin in `BoardInfo`; call it for any case
   your hardware can't do rather than implementing every parameter combination.
4. **Extras** — screen dragging (`SetSplitPosition`), DPMS, flicker fixer, overlays.

### Stage 1 minimum

Constant data: `MemoryBase`, `MemorySize`, `BoardName`, `BoardType`, `BitsPerCannon`,
`Flags`, `RGBFormats`, `SoftSpriteFlags`, and the four `MAXMODES`-indexed arrays
(`MaxHorValue`, `MaxVerValue`, `MaxHorResolution`, `MaxVerResolution`) plus
`PixelClockCount`. `RegisterBase` / `MemoryIOBase` if the chip has port or MMIO
registers.

Functions: `SetSwitch`, `SetColorArray`, `SetDAC`, `SetGC`, `SetPanning`,
`CalculateBytesPerRow`, `CalculateMemory`, `GetCompatibleFormats`, `SetDisplay`,
`ResolvePixelClock`, `GetPixelClock`, `SetClock`, `SetMemoryMode`, `WaitVerticalSync`.
Add `SetWriteMask` / `SetClearMask` / `SetReadPlane` only if you offer
`RGBFF_PLANAR`; `GetVSyncState` is cheap and worth doing.

Note the division of labour that trips people up: **`SetGC` programs the timing
(CRTC/sequencer), `SetDAC` programs the pixel format (RAMDAC), `SetPanning` programs
the display start address, `SetClock` programs the pixel clock.** Each one touches only
its own part. `SetGC` in particular must *not* set the framebuffer base — P96 will call
`SetPanning` for that.

## Writing FindCard and InitCard

`FindCard` iterates over candidate hardware and claims **one unclaimed instance**, so
that a second board of the same type gets picked up by a second driver instance:

- **Zorro / AutoConfig**: `FindConfigDev(prev, manufacturer, product)` in a loop;
  a board is free if `CDB_CONFIGME` is still set in `cd_Flags`. `bclr` that bit —
  the `bclr` result tells you whether you won the race. Continue the loop if it was
  already clear.
- **PCI**: `pci_find_device()` from `openpci.library`, then `pci_obtain_card()`.
  Failure means someone else has it; keep iterating.
- **Anything else**: use that hardware's own arbitration; if the board can only exist
  once, an internal use counter in the library base is acceptable.

`FindCard` also fills in the memory map: `MemoryBase`, `MemorySize`,
`MemorySpaceBase`/`MemorySpaceSize` (all aperture regions — needed for MMU cache
setup), `RegisterBase`, `MemoryIOBase`, and optionally `MaxPlanarMemory`.

`InitCard` runs after `rtg.library` is up. It sets card-level fields *first*
(`BoardType`, `PaletteChipType`, `ChipFlags`, `PixelClockCount` if the clock generator
is on the card, `HardInterrupt` via `AddIntServer`), then calls `InitChip` through the
chip library, then **overrides** whatever chip defaults the board wiring invalidates.
The classic example is in the bundled PiccoloSD64 source: the board swaps the red and
blue DAC lines, so after `InitChip` it clears the `B8G8R8`-family bits from
`bi->RGBFormats` and sets the `R8G8B8` ones instead, and replaces the chip's
`SetColorArray` and `SetSpriteColor` with card-specific versions that write the
components in the other order.

`InitCard` also parses Tool Types (`char **`, `NAME=VALUE`, NULL-terminated) for
board-specific settings.

Interrupt handlers must be trivial: identify and clear the hardware interrupt, then
`Cause()` `bi->SoftInterrupt` and return. Set `BIB_VBLANKINTERRUPT` and provide
`SetInterrupt` so P96 can mask it during screen switches.

## Reference material

Read the file that matches the task rather than everything:

| File | When to read |
|---|---|
| `references/boardinfo-fields.md` | Every constant-data field and every `BIB_`/`BIF_` flag, in detail. Read when filling in `BoardInfo` or deciding which flags your hardware justifies. |
| `references/functions-core.md` | Register-level specs for the frame-buffer, clock, memory-mode, sprite, DPMS and feature functions. Read before implementing or reviewing any of them. |
| `references/functions-blitter.md` | Register-level specs for the 2D acceleration functions, including the 4-bit minterm encoding, the `Line` Bresenham contract, and the `ColorIndexMapping` layouts. |
| `references/structures.md` | Field-by-field `BoardInfo`, `ModeInfo`, `RenderInfo`, `Template`, `Pattern`, `Line`, `BitMapExtra`, and the `RGBFTYPE` / `BTYPE` / `GCTYPE` / `PCTYPE` enums. |
| `references/writing-in-c.md` | Register-argument macros, the stubs needed for register-preserving functions, and the build/setup notes. |
| `references/worked-examples.md` | Guided tour of the two bundled driver sources with line references — what to copy from where. |
| `references/mode-registration.md` | **Read this before writing any mode-related code.** Where display modes actually come from (settings file + `Picasso96Mode`, not the driver), the `BoardType` whitelist that gates it, and the vector truth table showing what silently never runs without it. Undocumented upstream and the commonest wall a new driver hits. |
| `references/verifying.md` | How to settle an API question against `rtg.library` itself — hunk parsing, m68k disassembly, computing BoardInfo field offsets. Use when the docs, the headers and a driver disagree. |
| `references/real-world-drivers.md` | **Read this early for any modern board.** Three actively maintained C drivers (ZZ9000, VideoCore, mntgfx): pure-C library skeletons, where `a6` really points, what the minimal function set looks like in practice, and where the shipped headers disagree with each other. |

Bundled verbatim sources (P96 3.6.0, CC-BY, see `references/source/README.md`):

- `references/source/include/` — `boardinfo.h`, `boardinfo.i`, `settings.h`,
  `settings.i`, `macros.i`, `libraries/Picasso96.h`, `libraries/Picasso96.i`,
  `clib/Picasso96_chip_protos.h`
- `references/source/examples/` — `PiccoloSD64.card.asm` (complete card driver, ~700
  lines), `CirrusGD5434.chip.asm` (complete chip driver, ~5500 lines),
  `CirrusGD5434.i` (VGA register names and access macros), `macros.i`

**When a struct offset, flag value, enum member, or exact prototype matters, read it
out of the bundled headers rather than reciting it from memory.** These files are the
authority; the prose in this skill is a guide to them.

The headers and the iComp wiki occasionally disagree, and the headers also expose
functions the wiki never documents (`ScrollPlanar`, `UpdatePlanar`, `WriteYUVRect`,
`GetVBeamPos`, `AllocBitMap`/`FreeBitMap`/`GetBitMapAttr` — all real, all installed by
VideoCore.card). One conflict has been settled by disassembling the library:
`SetPanning`'s height is in **`d3`**, as the header says, not `d4` as the wiki says —
see `references/functions-core.md`.

The lesson from that episode is worth keeping. A shipping driver is not automatically
authoritative: ZZ9000.card declares the height in `d4` and works perfectly, because it
never reads the parameter. When sources conflict, prefer evidence in this order —
**the library binary, then the header that ships with it, then a driver that
demonstrably exercises the disputed path, then the wiki.** `references/verifying.md`
shows how to check against the binary; it takes about ten minutes.

## Debugging by symptom

| Symptom | Look at |
|---|---|
| Board initialises but no modes appear, or `ModeNotAvailable` returns 8192 | No settings file attached — and `AttachSettings` won't attach one to an unregistered `BoardType`. `references/mode-registration.md` |
| `SetGC`/`SetPanning`/`ResolvePixelClock` never called; sprite vectors dead; `bi->BitMapExtra` NULL | All one symptom: the mode isn't settings-attached to a whitelisted board. Not a bug in your vectors — `references/mode-registration.md` |
| Screen opens and renders, but `P96BMA_ISONBOARD` is 0 | `MemorySize` has no slack for P96's allocator bookkeeping; the bitmap silently fell back to system RAM |
| Nothing at all on the RTG output | `SetSwitch` and `BIB_INDISPLAYCHAIN`; `SetDisplay`; did `FindCard` return TRUE and claim the board? |
| Picture, but colours are inverted/swapped | Board wiring vs chip `RGBFormats` — override in `InitCard`; check `SetColorArray` component order and `BitsPerCannon` shifting |
| Correct image, wrong geometry or rolling | `SetGC` CRTC programming; `MaxHorValue`/`MaxVerValue` limits; `ResolvePixelClock`/`SetClock` numerator/denominator |
| Screen shifted, or scrolling tears | `SetPanning` — and remember it must copy XOffset/YOffset into `bi->XOffset`/`bi->YOffset`, or the sprite lands in the wrong place |
| Mouse pointer offset, doubled or halved | `BIB_DBLSCANDBLSPRITEY`, `BIB_ILACEHALFSPRITEY`, `BIB_DBLCLOCKHALFSPRITEX`; sprite position arithmetic uses `XPos - bi->XOffset` and `YPos - bi->YOffset + bi->YSplit` |
| Sprite absent in one depth only | `SoftSpriteFlags`, or implement `EnableSoftSprite` for finer control |
| Corruption only with acceleration on | Test with the `NOBLITTER` Tool Type; if it goes away, your blitter path mishandles some minterm/mask combination — fall back to the matching `...Default` function |
| Bitmaps corrupt when switching depth | `GetCompatibleFormats`, `SetMemoryMode` aperture handling, `CalculateMemory` |
| Random corruption under 040/060 | `BIB_CACHEMODECHANGE` set without valid `MemorySpaceBase`/`MemorySpaceSize` |
| Works with one board, breaks with two | Static/global variables — move the state into `CardData`/`ChipData` |

## Version awareness

**Measured P96 release to library version mapping** (read from each release's
`rtg.library` `$VER` string and RomTag):

| P96 release | rtg.library | Built |
|---|---|---|
| 3.4.0 | 43.538 | 29.07.2023 |
| 3.5.0 | 43.701 | 20.12.2024 |
| 3.6.2 | 43.760 | 18.12.2025 |

`LIB_VERSION` is **43 throughout**. Only `LIB_REVISION` advances. There is no V44 or V45
anywhere in the 3.x line.

This matters because the iComp wiki gates features on rtg.library versions that do not
exist — it says `SetPanning`'s height and `CalculateBytesPerRow`'s height/ModeInfo arrive
in "version 44", and `BIB_VGASCREENSPLIT` in "V45". Yet 43.538 (P96 3.4.0) already passes
the height.

> A driver that writes `if (rtgVersion >= 44)` never takes the branch, on any P96 that
> has ever shipped, and silently disables a feature that is present. This is a trap you
> can fall into by following the documentation exactly.

**Feature-probe instead of version-gate.** P96 pre-fills the BoardInfo function pointers
with its defaults, so a NULL pointer means "this P96 predates the field". The bundled
PiccoloSD64 driver does exactly this before using a newer feature:

```
        tst.l   (gbi_GetVSyncState,a2)
        beq     .checkdone              ; Old Picasso96 version
```

That test is cheap, needs no version table, and stays correct through renumbering. Use
it for anything you're unsure about.

If you must have a number, note that you cannot read it from `bi->CardBase` — that is
*your* library base, not P96's. Open `rtg.library` yourself and read `lib_Version` and
`lib_Revision`, and gate on the **revision** within version 43 (see the table above)
rather than on a version bump that has never come.

The P96 *release* numbers in the documentation are more trustworthy than its
rtg.library version numbers, but are not directly readable at runtime:
`SetDAC` region (`d0`) — 3.3.0+; `SetPanning` height (`d3`) and `CalculateBytesPerRow`
height/ModeInfo (`d1`/`a1`) — 3.3.1+; `AllocCardMem` bytesperrow/ModeInfo/format —
3.5.0+; `SetSplitPosition`, `AllocCardMemAbs`, `ReInitMemory`, `MaxPlanarMemory` — 3.0+;
`EnableSoftSprite` — 2.4.0+.

There is no single canonical `boardinfo.h` in circulation — the copies shipped with
different drivers differ in length, in which fields exist, and in at least one register
assignment. When porting between drivers, diff the headers first.

New `BTYPE` board identifiers and `PCTYPE` palette-chip identifiers are allocated by
iComp / the P96 team — request one for hardware you intend to ship, and use
`BT_Prototype7` meanwhile — but note an unregistered type cannot have a settings file
attached, which means no real modes and a large part of the ABI never running. See
`references/mode-registration.md`. Upstream documentation: <http://wiki.icomp.de/wiki/P96_Driver_Development>
and <https://wiki.icomp.de/wiki/P96>.
