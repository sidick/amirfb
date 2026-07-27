# Mode registration: where display modes actually come from

**A card driver does not register display modes. It sets `BoardType` and stops.**
Resolution and mode management belongs entirely to `Devs:Picasso96Settings` plus the
`AttachSettings` / `Picasso96Mode` tools — outside driver code.

This is the least obvious thing about the whole API, and getting it wrong produces a
board that initialises, enumerates, opens screens and draws correctly while a large part
of the BoardInfo ABI silently never runs.

## Contents

- [The authority for this](#the-authority-for-this)
- [The BoardType whitelist gate](#the-boardtype-whitelist-gate)
- [What happens if you register modes yourself](#what-happens-if-you-register-modes-yourself)
- [The vector truth table](#the-vector-truth-table)
- [The working procedure](#the-working-procedure)
- [Masquerading as a registered board](#masquerading-as-a-registered-board)
- [Settings file format notes](#settings-file-format-notes)
- [Bound MaxBMWidth / MaxBMHeight before generating modes](#bound-maxbmwidth--maxbmheight-before-generating-modes)
- [Diagnostics](#diagnostics)

## The authority for this

Search the bundled iComp reference driver — `source/examples/PiccoloSD64.card.asm`, a
real shipped driver — for `ResolutionsList`, `AttachSettings` or `Picasso96Settings`.
**Zero hits.** Its entire board-identity contribution is one instruction:

```
move.l  #BT_PiccoloSD64,(gbi_BoardType,a2)
```

The same holds for every open modern driver: ZZ9000, MNT VA2000 and Emu68's
VideoCore.card all leave `bi->ResolutionsList` alone (the struct appears only in their
vendored headers). ZZ9000's installer ships an actual `Devs/Picasso96Settings` P96S FORM
file, and the repo even carries a format-validation test for it.

The one counter-example is **Amiberry's `uaegfx`**, which does build `LibResolution`
nodes and `AddTail()` them. That is the emulator's own specially-integrated board, not a
representative driver — copying it is what leads people astray.

## The BoardType whitelist gate

`AttachSettings` refuses to attach a settings file to a board whose name is not on a
hardcoded list. Running `AttachSettings <name> <boardnumber> Verbose` against an
unregistered board prints exactly this (P96 3.6.2):

```
BoardName amirfb.card not supported, supported names are:
oMniBus Graffity CyberVision Domino Merlin PicassoII Piccolo RetinaBLT
Spectrum PicassoIV PiccoloSD64 A2410 Pixel64 uaegfx CVision3D Altais
Prometheus Mediator powerfb powerpci CVisionPPC GREX VA2000 ZZ9000
Retina Visiona GVP110 GBA-PII++ RainbowII Voodoo Matrox S3ViRGE
IndiECS RageXL Radeon PiStorm
```

That is the `BTYPE` enum as a name whitelist, community boards included. **A board using
`BT_Prototype7` — the SDK's own placeholder for "no assigned type yet" — can never have
a settings file attached, and therefore can never get real modes.**

So `BoardType` is load-bearing after all, but not in the way it first appears: it does
not gate the driver's own `ResolutionsList` path or basic operation. It gates the
*settings machinery*, which is the only supported route to real modes.

Request a real `BTYPE` from iComp (jens@icomp.de, thomas.richter@alumni.tu-berlin.de)
for anything you intend to ship. They do assign them to community projects —
`BT_MNT_VA2000`, `BT_MNT_ZZ9000` and `BT_PiStorm` are all on that list.

## What happens if you register modes yourself

Building `LibResolution` + `ModeInfo` and `AddTail()`ing them onto `bi->ResolutionsList`
during `InitCard` **does work, partially**, which is exactly what makes it a trap:

- modes enumerate in `ModeList` and the display database
- `ModeNotAvailable()` returns 0
- screens open through both `p96OpenScreenTags` and plain `OpenScreenTagList`
- rendering works, bitmaps land on the board, `P96BMA_ISONBOARD` is 1

and yet **the entire mode-timing and display-activation vector group never runs.** Modes
obtained this way are second-class: `rtg.library` only routes through the activation
vectors for resolutions it considers real, meaning settings-attached to a recognised
board.

Without a settings file you also get one auto-generated placeholder per declared
`RGBFormat`, at a fixed small size (320×200-class), unaffected by
`MaxHorResolution`/`MaxVerResolution` — those are ceilings, not requests. That
placeholder is enumerable but not openable; `ModeNotAvailable()` returns **8192
(0x2000)**, a bit outside the documented `DI_AVAIL_*` values.

## The vector truth table

Per-vector call counters on all 29 BoardInfo vectors, under real iComp P96 3.6.2, with
modes supplied via `ResolutionsList` rather than a settings file. Boot plus interactive
use:

| Fires | Count | Never fires |
|---|---|---|
| `SetSwitch` | 1 (boot) | **`SetGC`, `SetPanning`, `ResolvePixelClock`, `GetPixelClock`, `SetClock`** |
| `SetColorArray` | 1 (boot) | `SetDAC`, `SetWriteMask`, `SetClearMask`, `SetReadPlane` |
| `SetDisplay` | 2 (boot) | `WaitVerticalSync`, `SetInterrupt`, the entire `SetSprite*` family |
| `SetMemoryMode` | 200+ | `SetSplitPosition`, `ReInitMemory`, `AllocCardMemAbs` |
| `WaitBlitter` | 400+ | `SetDPMSLevel`, `GetVSyncState`, `GetVBeamPos` |
| `CalculateBytesPerRow`, `CalculateMemory`, `GetCompatibleFormats` | handfuls | |

The core runs a minimal activation pass — switch, colours, display-enable — and skips
everything that consumes mode *timing*, plus everything downstream of an actively
displayed mode. Same result on free P96 40.x and on 3.6.2, so this is **not version
drift**.

Knock-on effects worth knowing, because they look like separate bugs:

- **Sprite machinery is dead.** Even with `BIF_HARDWARESPRITE` set and
  `SoftSpriteFlags = 0` (ZZ9000's configuration), you get one `SetSpritePosition(0,0)`
  at init and nothing else — no `SetSprite`, `SetSpriteImage` or `SetSpriteColor`.
  `bi->MouseImage` stays NULL and `bi->MouseX/Y` stay 0, so it isn't pollable either.
  `EnableSoftSprite` is never called under the soft-sprite configuration.
- **`bi->BitMapExtra` is never populated**, because population happens in the display
  path.

When the modes are settings-attached to a recognised board, the `SetGC` / `SetPanning` /
`ResolvePixelClock` group starts firing and the pointer renders — verified live at
768×576.

## The working procedure

1. Give the board a **whitelisted `BoardType`** (a real assigned one, or a masquerade for
   development).
2. In the guest, run **`Picasso96Mode`**.
3. Use its top-left toolbar icon — *create all the modes*.
4. **Setting menu → Attach setting to → `<your board>`** (shortcut Amiga-0).
5. Save, then reboot.

The GUI path is what works. Both alternatives failed in testing: a hand-built settings
file dropped at `Devs:Picasso96Settings` had no effect, and the `AttachSettings` CLI
returned `Could not open File` / `Could not find any settings!` even with a
byte-correct file present. Note the CLI takes at most three arguments
(`<name> <number> Verbose`); there is no positional slot for a settings file.

Ship a settings file with the driver for end users — without one, timing activation
never engages at all.

## Masquerading as a registered board

A precedented development workaround while a real `BTYPE` is pending. Emu68's
VideoCore.card does exactly this behind a ToolType: it defaults to
`bi->BoardType = BT_PiStorm` (its own assigned type) and switches to `BT_uaegfx` when
`VC4_LEGACY_ID` is set.

Two things to copy from that precedent:

- **Match the chip-type fields too.** VideoCore pairs the `BT_uaegfx` masquerade with
  matching `PaletteChipType` and `GraphicsControllerType`. Leaving those at `PCT_Unknown`
  / `GCT_Unknown` under a masquerade is inconsistent and may matter.
- **Make it a ToolType, not a compile-time constant**, so the same binary serves both an
  old core and a properly registered one.

Prefer `BT_uaegfx` under emulation. Avoid `BT_CVisionPPC` and `BT_Altais` — both have
board-specific workaround branches inside `rtg.library` (verified by disassembly, see
`boardinfo-fields.md`).

Masquerade is a development and legacy-core workaround, not a shipping answer.

## Settings file format notes

The on-disk format is an IFF `FORM P96S` containing `ANNO`, `STHD` (settings header:
BoardType, LocalOrdering, LastSelected, name), `BDNM` (board name), then `RSHD`
(resolution header: DisplayID, width, height, active, flags, name) each followed by
`MIHD` (mode info: the `ModeInfo` timing fields) per depth.

One field trips people up: **`ModeInfo.Active` is a 16-bit `WORD` on disk**, not the
4-byte `BOOL` the in-memory struct suggests. Confirmed byte-for-byte against a file
written by `Picasso96Mode` itself.

If you need certainty about the format, have `Picasso96Mode` write one and diff against
it — that removes all guesswork at once.

## Bound MaxBMWidth / MaxBMHeight before generating modes

Both default to **4096×4096** if you don't set them. Leave them there and
`Picasso96Mode`'s *create all the modes* will generate an enormous settings file, which
has been observed to correlate with serious guest responsiveness problems and slow boots.

Set them to what your board can actually hold, before anyone runs the mode generator.

## Related trap: size your memory arena with slack

A `MemorySize` sized to exactly one framebuffer (e.g. 960,000 bytes for 800×600×16) has
no room for P96's own bitmap-allocator bookkeeping, and the allocator silently falls back
to system RAM. Everything still renders correctly, so nothing looks wrong — but the
pixels are nowhere near your VRAM, which is fatal for any driver that scans out or
transmits the framebuffer. Check `p96GetBitMapAttr(P96BMA_ISONBOARD)`; declare a real
arena with headroom, separate from the exact framebuffer byte count.

## Diagnostics

1. `P96CheckBoards` — did the board initialise, with the right memory and formats?
2. `AttachSettings <boardname> <n> Verbose` — the fastest way to learn whether your
   `BoardType` is recognised at all. The "not supported" list is the whitelist.
3. A generic `NextDisplayInfo()` / `GetDisplayInfoData()` walk — what did the core
   *actually* register?
4. `FindDisplayInfo(id)` then `ModeNotAvailable(id)` — findable, and if so what is the
   rejection reason? 0x2000 means the auto-placeholder.
5. **Per-vector call counters on every BoardInfo vector**, dumped over serial. This is
   the highest-value diagnostic on this whole page: it distinguishes "my vector is
   broken" from "my vector is never called", which are completely different problems and
   look identical from the outside.
6. `p96GetBitMapAttr(P96BMA_ISONBOARD)` — did the bitmap land on your board?
