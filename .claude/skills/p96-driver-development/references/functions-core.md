# Core driver functions

Register-level contracts for the frame-buffer, clock, memory, sprite and extra
functions. 2D acceleration lives in `functions-blitter.md`.

Unless a function says otherwise, **`d0`/`d1`/`a0`/`a1` are scratch** and may be
clobbered. `a0` always holds `struct BoardInfo *`. `a6` is *not* your library base.
Two functions must preserve **all** registers and are flagged below.

## Contents

- [Display setup](#display-setup): SetSwitch, SetDisplay, SetGC, SetDAC, SetPanning, SetColorArray
- [Geometry and memory](#geometry-and-memory): CalculateBytesPerRow, CalculateMemory, GetCompatibleFormats, SetMemoryMode
- [Planar plumbing](#planar-plumbing): SetWriteMask, SetClearMask, SetReadPlane
- [Clocks](#clocks): ResolvePixelClock, GetPixelClock, SetClock
- [Sync and interrupts](#sync-and-interrupts): WaitVerticalSync, GetVSyncState, SetInterrupt
- [Hardware sprite](#hardware-sprite): SetSprite, SetSpritePosition, SetSpriteImage, SetSpriteColor, EnableSoftSprite
- [Screen splitting and DAC switching](#screen-splitting-and-dac-switching): SetSplitPosition, GetCompatibleDACFormats, CoerceMode
- [Memory management overrides](#memory-management-overrides): AllocCardMem, FreeCardMem, AllocCardMemAbs, ReInitMemory
- [Extras](#extras): SetDPMSLevel, ResetChip
- [Special features](#special-features): CreateFeature, GetFeatureAttrs, SetFeatureAttrs, DeleteFeature

---

## Display setup

### SetSwitch — `bi(a0)`, `state.w(d0)` → `oldstate.w(d0)`

Controls the on-board VGA pass-through switch. `d0 == 0` routes the external video
input to the board's output; `d0 == 1` routes the on-board chip's output. Return the
previous state.

Cache the state (conventionally in `bi->MoniSwitch`) so you don't switch needlessly —
real switches make the monitor resync. If the board has no switch, clear
`BIB_INDISPLAYCHAIN` and make this a bare `rts`.

### SetDisplay — `bi(a0)`, `state(d0)`

Blank or unblank the video output. Sync must keep running while blanked, and
`WaitVerticalSync` must keep working. On VGA this is bit 5 of the sequencer's
`TS_TSMode` register.

### SetGC — `bi(a0)`, `mi(a1)` = `struct ModeInfo *`, `border(d0)` = BOOL

Program the display *timing* from the ModeInfo, and apply border blanking from `d0`.
Copy `d0` into `bi->Border`. You may modify the ModeInfo (e.g. adjust `mi->Flags`) to
reflect what the chip can actually do.

This is the CRTC/sequencer function. **Do not touch the RAMDAC** (that's `SetDAC`) and
**do not set the display start address** (that's `SetPanning`).

### SetDAC — `bi(a0)`, `region.w(d0)`, `RGBFormat(d7)`

Reprogram the RAMDAC for the pixel format in `d7` — chunky vs hi-colour vs true colour.

`d0` only carries meaning when you set `BIB_DACSWITCH`: 0 means the whole screen, or
the part above the split; 1 means below the split. With a split active P96 calls twice,
`d0=0` then `d0=1`. `d0` is not populated before P96 3.3.0, so check the rtg.library
version before trusting it.

### SetPanning — `bi(a0)`, `Memory(a1)`, `Width.w(d0)`, `XOffset.w(d1)`, `YOffset.w(d2)`, `MaxX.w(d3 — see note)`, `RGBFormat(d7)`

Set the view origin. `a1` is the screen bitmap start as an **Amiga address** — subtract
`bi->MemoryBase` to get the offset the chip wants.

**Must copy `d1` and `d2` into `bi->XOffset` and `bi->YOffset`**, or sprite positioning
breaks. From the base address and the offsets, compute the linear start address and
the fine-panning register values.

With a split screen only the background (top) screen pans, so `d7` is the background
screen's format; the front screen's width always equals its mode width because P96
disables splitting for autoscroll screens.

`d4` (height) arrives only from P96 3.3.1 / rtg.library V44. Chips like the INMOS
G300/G364 need it; most don't.

> **Settled two ways now, and they disagree — trust the live trace.** The disassembly
> below (P96 3.4.0/3.5.0/3.6.2, all three identical at the call site) reads `d3` from
> `BitMapExtra + 0x2a` and the field there was assumed to be "height" by name:
>
> ```
> a0 = struct BoardInfo *
> a1 = bme->RenderInfo.Memory     (BitMapExtra + 0x1c)
> d0 = bme->Width                 (BitMapExtra + 0x28)
> d1 = XOffset
> d2 = YOffset
> d3 = <value at BitMapExtra + 0x2a>
> d7 = RGBFormat                  (gbi_RGBFormat 0x232, or BitMapExtra + 0x24)
> ```
>
> But a **live trace** (amirfb project, issue #65, free P96 40.x, two differently-sized
> mode activations logged from inside a real `SetPanning`) got `d3=799` at `Width=800`
> and `d3=639` at `Width=640` — both exactly `Width - 1`, and neither matches either
> mode's actual height (600, 480). So whatever `BitMapExtra + 0x2a` is called
> internally, the value P96 actually puts in `d3` is **`MaxX`, the bitmap's rightmost
> valid column (Width − 1)** — not height. Two adjacent BitMapExtra fields easily
> explain a one-word misattribution from static disassembly alone; the live value is
> unambiguous either way. The register did not move (still `d3`, matching the P96 3.6.0
> `boardinfo.h`'s `__REGD3`) — only the field's identity was wrong.
>
> **Practical effect on the "no migration hazard" / "just use d3" conclusion: none.**
> `d3` is still always populated, still needs no version check. It just isn't height —
> a driver that actually wants scan-out height (rare; see the INMOS G300/G364 note
> above, gated on P96 3.3.1+/V44's separate `d4`/height-via-ModeInfo path) cannot get it
> from `d3`.
>
> **Why the disassembly-only conclusion looked airtight:** ZZ9000.card declares
> `__REGD4(UWORD height)` and never reads the parameter — the word `height` appears
> once, in the declaration. VideoCore.card omits it from its prototype entirely. A wrong
> register/field for an argument nobody reads produces no symptom, so neither a working
> driver nor a static disassembly catches it. This is why "a shipping driver must be
> right" was the wrong inference, and — one level deeper — why "disassembly settles it"
> can still be wrong too: a field's *name* in a hand-reconstructed struct layout is a
> guess dressed as a fact until something actually reads the value live.
>
> Simplest resolution remains: most drivers never need `d3` at all — derive panning from
> `Width`/`XOffset`/`YOffset` and the ModeInfo, and don't declare the argument.

### SetColorArray — `bi(a0)`, `startindex.w(d0)`, `count.w(d1)`

Copy `count` entries from `bi->CLUT` starting at `startindex` into the hardware
palette. CLUT entries are always 8 bits per component over the full 0–255 range —
shift them to match `bi->BitsPerCannon` (`lsr.b #(8-BitsPerCannon)`).

With `BIB_PALETTESWITCH`, `startindex` may run to 511: 0–255 is the top-of-screen
palette, 256–511 the below-split palette.

Boards that swap colour lines override the chip's version here and write the
components in the board's order — the bundled PiccoloSD64 card driver does exactly
this (writes blue, green, red).

## Geometry and memory

### CalculateBytesPerRow — `bi(a0)`, `Width.w(d0)`, `height.w(d1)`, `mi(a1)`, `RGBFormat(d7)` → `Count.w(d0)`

Bytes from one bitmap line to the next for a bitmap `Width` pixels wide in format
`d7`. P96 sizes bitmap allocations with this. **Return 0 if the bitmap cannot be
realised even by rounding the width up.**

Rounding up is normal — the S3 Trio can't blit arbitrary widths, so its driver rounds
to the next supported one.

`a1` non-NULL means a *displayable* bitmap and describes the mode; NULL means an
off-screen bitmap where the mode is irrelevant. If the ModeInfo dimensions differ from
`d0`/`d1`, panning will be needed and stricter limits may apply. Both `d1` and `a1`
only exist from P96 3.3.1 / rtg.library V44 — version-check before using them.

The bundled Cirrus implementation is a clean model: a jump table indexed by `RGBFTYPE`
maps each format to nibble / byte / word / triple-byte / longword scaling, then a final
width check returns 0 past the panning limit.

### CalculateMemory — `bi(a0)`, `Memory(a1)`, `ri(d0)`, `RGBFormat(d7)` → `Address(d0)`

Translate a logical 68k address to the physical 68k address to use for format `d7`.
On boards with a single aperture this is the identity function — the Cirrus driver is
literally `move.l a1,d0 / rts`. On boards with byte- or word-swapping apertures, map
the address into the aperture window appropriate to `d7`.

`d0` on entry (P96 3.5.0+) is either NULL or a `struct RenderInfo *` describing the
bitmap this address belongs to. Its `RGBFormat` and `BytesPerRow` are valid; its
`Memory` is what you are being asked to supply. NULL happens when P96 is computing a
sprite buffer target or probing whether an aperture switch is needed.

### GetCompatibleFormats — `bi(a0)`, `RGBFormat(d7)` → `mask(d0)`

Return a **bitmask** of every format that can coexist with format `d7` (a bit *number*)
without an aperture reconfiguration via `SetMemoryMode`. Note the asymmetry: argument
is an index, result is a mask.

From P96 3.2.0 on, P96 no longer migrates bitmaps off-board when apertures change —
it assumes video RAM contents survive an aperture switch and switches on the fly.
Bitmaps are now only migrated across a planar↔chunky change.

### SetMemoryMode — `bi(a0)`, `RGBFormat(d7)` — **must preserve all registers**

Set the aperture configuration for format `d7`: typically enabling VGA chain-4 for
chunky/direct modes and disabling it for planar, plus any byte/word-swap aperture
selection.

Any two formats needing different settings in the *same* aperture window must be
reported incompatible by `GetCompatibleFormats`, because data in that window appears
to change when the mode is switched.

Called from blitter inner loops, so cache the current mode (the Cirrus driver keeps it
in `ChipData[0]`) and return immediately when unchanged.

## Planar plumbing

Only called for `RGBFB_PLANAR`. Skip them entirely if you don't advertise
`RGBFF_PLANAR`.

### SetWriteMask — `bi(a0)`, `mask.b(d0)` — **must preserve all registers**

Route writes to the selected VGA planes. Normally the sequencer's `WritePlaneMask`.

### SetClearMask — `bi(a0)`, `mask.b(d0)`

Select which planes are *cleared* on a write regardless of data written; a 1-bit means
"clear this plane". Also copy the mask into `bi->ClearMask`. Typically write 0 into the
graphics controller's Set/Reset register and the mask into Enable Set/Reset.

### SetReadPlane — `bi(a0)`, `plane.b(d0)`

Select which single plane reads return. `d0` is a plane **index 0–3, not a mask**.
Typically the graphics controller's Read Map Select register.

## Clocks

### ResolvePixelClock — `bi(a0)`, `mi(a1)`, `pixelclock.l(d0)`, `RGBFormat(d7)` → `index(d0)`

Convert a target pixel clock in Hz to an index into the driver's internal clock table.
Also fill in `mi->pll1`/`mi->pll2` (numerator/denominator, or clock number and divider
depending on the chip) and the achieved clock in `mi->PixelClock`. You may clear
`GMF_INTERLACE` or `GMF_DOUBLECLOCK` in `mi->Flags` if unsupported, or set
`GMF_DOUBLECLOCK` when the chosen clock requires it. `SetClock` later consumes what
you deposit here.

### GetPixelClock — `bi(a0)`, `mi(a1)`, `index(d0)`, `RGBFormat(d7)` → `pixelclock(d0)`

Inverse mapping: table index → Hz. The extra arguments exist because the index alone is
often insufficient — Cirrus 542x parts run true-colour modes at a third of the internal
clock, for instance.

### SetClock — `bi(a0)`

Program the pixel clock from `bi->ModeInfo` (and where relevant `bi->RGBFormat`),
using the numerator/denominator that `ResolvePixelClock` stored there.

## Sync and interrupts

### WaitVerticalSync — `bi(a0)`, `end(d0)` = BOOL

`end` FALSE: return once the vertical sync region has been *entered* (immediately if
already inside). `end` TRUE: return once it has been *left* (immediately if outside).

Must work even when the display is blanked via `SetDisplay`. Its real purpose is to
keep register changes off mid-screen, so if the hardware gives no blank indicator at
all, do a best-effort delay rather than hanging. Always bound the poll loop — the
bundled Cirrus version uses a 100000-iteration cap.

### GetVSyncState — `bi(a0)`, `expected(d0)` → BOOL `d0`

Non-zero if currently in vertical retrace, 0 if in the active area. P96 uses it to skip
a wait it doesn't need. On VGA this is bit 3 of `INPUTSTATUS1`. If the hardware can't
tell you, **return the `expected` argument unchanged** — that is always safe.

### SetInterrupt — `bi(a0)`, `state(d0)`

Enable or disable board interrupts. P96 disables them across screen switches. No-op if
the board has no interrupt. Provide it whenever `BIB_VBLANKINTERRUPT` is set.

The matching interrupt server (`bi->HardInterrupt`, `is_Code` supplied by you, added
with `AddIntServer` at a board-appropriate level) must do the minimum: check whether
*this* chip raised the interrupt, clear it, `Cause()` `bi->SoftInterrupt`, and set the
Z flag correctly for the interrupt chain (return 0 for "not mine", non-zero for
"handled").

## Hardware sprite

### SetSprite — `bi(a0)`, `activate(d0)`, `RGBFormat(d7)`

Enable or disable the hardware sprite. No-op if there is none.

### SetSpritePosition — `bi(a0)`, `XPos.w(d0)`, `YPos.w(d1)`, `RGBFormat(d7)`

Store `d0`/`d1` **unmodified** into `bi->MouseX`/`bi->MouseY`, then convert to
View-relative hardware coordinates:

```
sprite_xpos = XPos - bi->XOffset
sprite_ypos = YPos - bi->YOffset + bi->YSplit
```

(rtg.library currently also writes MouseX/MouseY itself before calling, but that
service may be withdrawn — do not rely on it.)

### SetSpriteImage — `bi(a0)`, `RGBFormat(d7)`

Load the shape from `bi->MouseImage`, which is interleaved pairs of words: first word
plane 1, second word plane 2, `bi->MouseHeight` pairs. Layout depends on the flags:

| Flags | Skip | Element | Result |
|---|---|---|---|
| neither `BIB_HIRESSPRITE` nor `BIB_BIGSPRITE` | first two 16-bit words | pairs of 16-bit words | ≤16 px wide |
| `BIB_HIRESSPRITE` | first two 32-bit longs | pairs of 32-bit longs | ≤32 px wide |
| `BIB_BIGSPRITE` | first two 16-bit words | pairs of 16-bit words | 16 px data upscaled 2× by *this function* to ≤32 px |

Any other combination is invalid. For `BIB_BIGSPRITE`, only the image needs scaling —
the coordinates are already adjusted for you.

### SetSpriteColor — `bi(a0)`, `index.b(d0)`, `red.b(d1)`, `green.b(d2)`, `blue.b(d3)`, `RGBFormat(d7)`

Set sprite colour `index` (0–2) from 8-bit RGB, scaling to the sprite palette's
precision. Most VGA chips only offer colours 0 and 2 selectably — colour 1 inverts the
background and can't be chosen. The bundled Cirrus driver simply ignores index 1 and
maps index 2 onto DAC entry 15.

### EnableSoftSprite — `bi(a0)`, `fmtflags.l(d0)`, `modeinfo(a1)` → BOOL

Return TRUE if a *software* sprite is required for this format and mode, FALSE if the
hardware sprite works. `d0` is `1 << RGBFormat`, i.e. a mask not an index. New in
rtg.library V41 (2.4.0). Undefined, P96 falls back to `SoftSpriteFlags & fmtflags`.
Implement it when the decision depends on more than the format alone — resolution,
double-clocking, interlace.

## Screen splitting and DAC switching

### SetSplitPosition — `bi(a0)`, `ypos.w(d0)`

Reset the raster pointer to video RAM offset 0 when line `ypos` is reached. `ypos == 0`
disables splitting. **Store `d0` into `bi->YSplit`** or sprite positioning breaks.

Only called when `BIB_VGASCREENSPLIT` is set (V42 / P96 3.0+). P96 arranges the
background (top) screen at the address given to `SetPanning` and the dragged (front)
screen at offset 0, guaranteeing the front screen doesn't pan and uses the same — or
since 3.3.0 a compatible — RGB format.

### GetCompatibleDACFormats — `bi(a0)`, `mi(a1)`, `RGBFormat(d7)` → `mask(d0)`

Required when `BIB_DACSWITCH` is set. Returns a **mask** of formats that can be
*displayed simultaneously* with `d7` on a split screen.

Deliberately different from `GetCompatibleFormats`: that one is about what the CPU can
read and write in video RAM without an aperture change; this one is about what the
RAMDAC can put on the glass at once. Endian-swapped apertures are typically
CPU-incompatible but display-compatible, since swapping happens between CPU and RAM
without changing the stored bits.

### CoerceMode — `bi(a0)`, `coerced(a1)`, `backmode(a2)`, `backrgb(d0)`, `frontrgb(d1)`, `backwidth.w(d2)`, `frontwidth.w(d3)` → `common width(d0)`

Required when `BIB_DACSWITCH` is set. Works out how a split screen showing two
different RGB formats must be laid out.

On entry `a1` describes the **front** (dragged) screen; on exit you must have rewritten
it to describe the **coerced background** mode. `a2` is the intended background mode and
must not be modified. Return the common line width in pixels of the coerced background
mode — most VGA chips have only one bytes-per-line register, so both screens must share
one — or 0 if coercion is impossible.

The front screen always keeps its intended format and dimensions; only the background
gets coerced, which can change pixel aspect and therefore visible width.

Worked example, coercing a hi-colour background against a chunky dragged screen where
the clock ratio doubles pixel width: halve `a1`'s mode width (half as many pixels fit),
double `d2` (2 bytes per hi-colour pixel), take `max(d2, d3)` in bytes, and halve the
result back to a hi-colour pixel count. Taking the maximum guarantees both screens fit
the shared bytes-per-line.

## Memory management overrides

**Do not replace these without a concrete reason.** The default allocator is fine for
almost everything and already guarantees 16-byte alignment.

The one good reason is stricter alignment: round the size up to your alignment and
call the original function, whose address you saved (in the driver's library base,
since it's the same for every instance, or in `BoardInfo`).

### AllocCardMem — `bi(a0)`, `size(d0)`, `force.w(d1)`, `system.w(d2)`, `bytesperrow.l(d3)`, `mi(a1)`, `RGBFormat(d7)` → `chunk(d0)`

Allocate board memory. `force` permits migrating other bitmaps out to system memory;
`system` permits migrating even currently visible ones.

`mi` is non-NULL only for displayable bitmaps (and then `bytesperrow` is meaningful and
the screen may be wider or narrower than the ModeInfo's active width); otherwise both
are NULL/0. `d3`, `a1` and `d7` only exist from P96 3.5.0 — though `d7` is always
supplied from 3.5.0 on regardless of displayability.

### FreeCardMem — `bi(a0)`, `membase(a1)`

Release a chunk. The size is *not* passed, so track it yourself if you override this.

### AllocCardMemAbs — `bi(a0)`, `size(d0)`, `membase(a1)`

Allocate a *specific* address range, moving or freeing whatever is in the way — same
urgency as `AllocCardMem` with both flags TRUE. Used to place a bitmap at video RAM
offset 0 for screen dragging. Freed with `FreeCardMem`. New in V42 (3.0).

**If you override `AllocCardMem` you must override this too** — otherwise P96 disables
it and screen dragging stops working.

### ReInitMemory — `bi(a0)`, `RGBFormat(d0)`

Free everything and rebuild the memory pool for format `d0`. P96 calls it when
switching to a format incompatible with the current one — in practice, to or from
planar, where legacy VGA aperture behaviour reshuffles bits as seen by the CPU and less
memory (typically 256K) is addressable.

The default frees all and re-initialises to `MemorySize` for chunky modes or
`MaxPlanarMemory` for planar. Note this function only adjusts the *pool*;
`SetMemoryMode` does the actual aperture change. New in V42 (3.0).

## Extras

### SetDPMSLevel — `bi(a0)`, `DPMSLevel.l(d0)`

`DPMS_ON`, `DPMS_STANDBY`, `DPMS_SUSPEND`, `DPMS_OFF` (see `boardinfo.h`). On VGA these
map onto the hsync/vsync enable combinations.

### ResetChip — `bi(a0)`

Re-initialise the chip after a client took direct hardware access. Currently reserved
and unused by rtg.library.

## Special features

Used for flicker fixers, video overlays, PIP windows and capture. Feature types:
`SFT_FLICKERFIXER`, `SFT_MEMORYWINDOW`, `SFT_VIDEOWINDOW`, `SFT_VIDEOCAPTURE`.

- **CreateFeature** — `bi(a0)`, `type(d0)`, `tags(a1)` → opaque feature pointer
- **GetFeatureAttrs** — `bi(a0)`, `featuredata(a1)`, `type(d0)`, `tags(a2)` → result
- **SetFeatureAttrs** — same signature as GetFeatureAttrs
- **DeleteFeature** — `bi(a0)`, `feature(a1)`, `type(d0)` → success

The feature structure is opaque to P96 — it's yours. Tags are `FA_*`, defined in
`boardinfo.h`; the full set is large. Broadly:

- P96 *sets* geometry and context: `FA_Onboard`, `FA_Active`, `FA_Left`, `FA_Top`,
  `FA_Width`, `FA_Height`, `FA_Occlusion`, `FA_Interlace`, `FA_PAL`, `FA_ModeInfo`,
  `FA_ModeFormat`, `FA_Colors`, `FA_Colors32`, `FA_NoMemory`, `FA_RenderFunc`,
  `FA_SaveFunc`, `FA_UserData`, `FA_Alignment`, `FA_ConstantBytesPerRow`,
  `FA_DoubleBuffer`, `FA_Pen`, `FA_ModeMemorySize`, `FA_BitmapWidth`, `FA_BitmapHeight`.
- The driver *supplies* capabilities: `FA_MinWidth`, `FA_MinHeight`, `FA_MaxWidth`,
  `FA_MaxHeight`, `FA_BitMap`.
- Both directions: `FA_Format`, `FA_SourceWidth`, `FA_SourceHeight`, `FA_Brightness`,
  `FA_ClipLeft`, `FA_ClipTop`, `FA_ClipWidth`, `FA_ClipHeight`.

Scaling is implied when `FA_SourceWidth`/`FA_SourceHeight` differ from
`FA_Width`/`FA_Height`. Read the tag list in `source/include/boardinfo.h` before
implementing — it is the authoritative list and includes tags not documented elsewhere.
