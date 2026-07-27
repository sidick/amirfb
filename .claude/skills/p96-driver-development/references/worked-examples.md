# Worked examples: the two bundled drivers

Two complete, shipping drivers are bundled in `source/examples/`. Together they form a
matched pair — the PiccoloSD64 card driver opens the CirrusGD5434 chip driver — so you
can see exactly where the card/chip boundary falls in practice.

Line numbers below refer to the bundled UTF-8 copies. Read the actual code before
writing your own version of any function; these notes tell you where to look and what
to notice.

## Contents

- [PiccoloSD64.card.asm — the card driver](#piccolosd64cardasm--the-card-driver)
- [CirrusGD5434.chip.asm — the chip driver](#cirrusgd5434chipasm--the-chip-driver)
- [CirrusGD5434.i — VGA register conventions](#cirrusgd5434i--vga-register-conventions)
- [What to copy, what to rewrite](#what-to-copy-what-to-rewrite)

---

## PiccoloSD64.card.asm — the card driver

640 lines, and only five of them are P96 functions. This is the whole point: a card
driver on top of an existing chip driver is *small*.

| Lines | What |
|---|---|
| 5–29 | Includes. Note `incdir /privateinclude` for `boardinfo.i` / `settings.i`, and the chip driver's own `.i` for register names. |
| 31–33 | `NAME` macro — the board name string appears in three places (card name, library name, chip path), so it's defined once. |
| 41–53 | RomTag, `RTF_AUTOINIT`. |
| 60–72 | Name strings. `ChipName` is `'picasso96/CirrusGD5434.chip'` assembled from a prefix, the chip's `CIRRUS34NAME` macro, and the suffix. |
| 74–106 | `InitTable`, `funcTable` (Open/Close/Expunge/Null, **then `FindCard`, `InitCard`**, then −1), `dataTable` with `LN_PRI` −50. |
| 108–127 | `initRoutine` — stores `ExecBase` and the seglist in the library base, opens `expansion.library`, alerts on failure. |
| 130–200 | Textbook `Open`/`Close`/`Expunge`/`Null`. |
| **208–261** | **`FindCard`.** Two `FindConfigDev` loops with manufacturer 2195: product 10 is the memory window, product 11 the register window. Each loop does `bclr #CDB_CONFIGME,(cd_Flags,a0)` and **branches back if the bit was already clear** — that's the "somebody else already claimed this one, keep looking" case, and it is what makes multiple identical boards work. |
| 230–243 | Board size determination: Zorro III always reports 16MB, so when the size is `0x01000000` the real size is decoded from `er_Type`'s `ERT_MEMMASK` bits instead. Nice example of not trusting AutoConfig blindly. |
| **265–443** | **`InitCard`.** Read this one closely; it's the most instructive routine in either file. |
| 277–296 | Tool Type scan. Note the guard at 277: it checks `gbi_GetVSyncState` is non-zero to detect an *older* P96 before using a newer feature — a cheap version-detection idiom. Uses `Stricmp` from `bi->UtilBase`. |
| 298–303 | Opens the chip library, stores it in `gbi_ChipBase`, bails out if it fails. |
| 305–312 | Interrupt setup: `is_Code` → `InterruptCode`, `AddIntServer` at `INTB_EXTER`, then sets `BIF_VBLANKINTERRUPT`. |
| 319–333 | Board wake-up: writes the board control register at `RegisterBase + 0x8000`, with `DELAY` loops (the `DELAY` macro is just `tst.b $bfe001`, the classic Amiga bus-settle delay). Caches the control byte in `gbi_MoniSwitch`. |
| 335–338 | **Calls `InitChip`** through `gbi_ChipBase`. |
| **340–345** | **The override.** The Piccolo swaps red and blue lines, so the chip's `B8G8R8`-family bits are cleared from `gbi_RGBFormats` and the `R8G8B8` ones set instead. Two instructions that make the whole board work. |
| 347–357 | Installs `BoardName`, `BoardType` (`BT_PiccoloSD64`), and four card-level function pointers overriding chip defaults: `SetSwitch`, `SetColorArray`, `SetSpriteColor`, `SetInterrupt`. |
| 359–360 | `MemorySpaceBase` and `BIF_CACHEMODECHANGE`. |
| 362–411 | RAM sizing by writing test patterns and checking for bank wraparound, with `CacheClearU` and a `nop` between writes to force write-through. `MemorySize` gets the size **minus `RESERVEDMEMORY`**; `MemorySpaceSize` gets the full size. |
| 413–420 | Failure path: removes the interrupt server before returning 0. Cleanup on the error path matters — `InitCard` failing without undoing `AddIntServer` leaves a dangling server. |
| 422–437 | If the chip has a blitter, sets `BIB_HASSPRITEBUFFER` and points `MouseSaveBuffer`/`MouseImageBuffer` at buffers *past the end of* `MemorySize` — inside the reserved region carved out earlier. |
| 451–474 | `SetSwitch`. Reads the cached `MoniSwitch`, flips bit 5, writes the control register, caches it back, and returns the old state rotated into a 0/1 boolean. |
| 477–524 | `SetColorArray`, overridden for the swapped colour lines: writes blue, green, red instead of red, green, blue. Shows the `BitsPerCannon` scaling (`moveq #8,d2 / sub.w gbi_BitsPerCannon`) and wraps the whole palette write in `DISABLE`/`ENABLE`. |
| 527–574 | `SetSpriteColor`, likewise swapped. Only handles indices 0 and 2 (index 2 maps to DAC entry 15); index 1 is the invert colour and is silently ignored. |
| 577–606 | `SetInterrupt`. Touches both the chip's CRTC vertical-sync-end register and the card's control register — the interrupt has an enable at each level. |
| **609–636** | **`InterruptCode`.** The model interrupt server: check `INPUTSTATUS0` bit 7 to see if this chip raised it, return with Z set if not; otherwise clear and re-arm the CRTC interrupt bit (preserving and restoring the CRTC index register!), then `Cause` `gbi_SoftInterrupt` and return with Z clear. Nothing else happens at interrupt level. |

## CirrusGD5434.chip.asm — the chip driver

5571 lines. You are unlikely to read it end to end; use it as a lookup table for "how
is this function actually done".

| Lines | What |
|---|---|
| 63–100 | Library boilerplate. `funcTable` has exactly one extra entry, `InitGC`, commented as the only externally visible function. `LN_PRI` −60. |
| **168–453** | **`InitGC`** (the `InitChip` vector). Worth reading in full — it is the canonical answer to "what must a chip driver initialise". |
| 174–182 | Types and flags first: `GraphicsControllerType`, `PaletteChipType`, chip flag bits, `RGBFormats`, `SoftSpriteFlags` (true colour can't do a hardware sprite on this part), `MaxPlanarMemory` = 256K minus sprite buffers. |
| 184–299 | Every function pointer installed, each with a comment marking it mandatory or optional. This block is effectively a checklist for a new driver. |
| 236–247 | The 68030-vs-040/060 `WaitBlitter` selection via `AttnFlags`. |
| 301–317 | `PixelClockCount[]` filled per mode type, with a separate table when `BIB_OVERCLOCK` is set. |
| 318–349 | `BitsPerCannon` = 6; `MaxHorValue`/`MaxVerValue` derived from the chip's register widths (9 bits horizontal ×8, 11 bits vertical); `MaxHorResolution`/`MaxVerResolution` per mode type — note they *fall* with depth (1600 chunky, 1280 hi-colour, 800 true colour). |
| 351–443 | Chip wake-up and a full register dump to a known 640×480×8 state: adapter sleep sequence, sequencer, CRTC, graphics controller, attribute controller, palette, hardware cursor, memory clock. If you are bringing up an unfamiliar VGA part, this is the shape of the code you need. |
| **456–992** | **`SetGC`.** The big one. Field-by-field translation of `ModeInfo` into CRTC registers, with labelled sections: `vertical_display_end`, `horizontal_total`, `horizontal_blank`, `horizontal_sync`, sync skew, `vertical_total`, `vertical_blank`, `vertical_sync`, `interlace`, `doublescan`, `polarity`, `bordercolor`. Each section shows how a logical timing value is split across VGA's scattered overflow bits. |
| 994–1179 | `SetPanning`. Note it stores `XOffset`/`YOffset` into BoardInfo and handles the fine pixel-panning register separately from the coarse start address. |
| **1181–1240** | **`CalculateBytesPerRow`.** A compact, copyable pattern: a jump table indexed by `RGBFTYPE` routes to nibble/byte/word/triple-byte/longword scaling, then a single width check returns 0 beyond the panning limit. |
| 1242–1251 | `CalculateMemory` — `move.l a1,d0 / rts`. Single-aperture boards need nothing more. |
| 1253–2172 | Sprite: enable, position, and six image-conversion routines (normal/zoomed/hires × planar/chunky). If your hardware sprite format differs, this is where the per-format expansion work lives. |
| 2137–2172 | `EnableSoftSprite` — the finer-grained alternative to `SoftSpriteFlags`. |
| 2220–2368 | `SetDAC`, including the DAC-switch (split-screen) path. |
| 2370–2413 | `SetColorArray` — compare with the card driver's overriding version. |
| 2415–2458 | `SetDPMSLevel`. |
| 2485–2535 | `WaitBlitter` (and the 030 variant at 2460). |
| 2537–4668 | The blitter functions: `BlitRect`, `BlitRectNoMaskComplete`, `FillRect`, `InvertRect`, `BlitPattern`, `BlitTemplate`, `BlitPlanar2Chunky`, plus `ROP_table` (2838), `DepthMask_table` (4320) and `Opcode_table` (4336). The tables are how minterms map onto the chip's raster ops. |
| 4877–4978 | The short mandatory functions: `SetDisplay`, `SetMemoryMode`, `SetWriteMask`, `SetReadPlane`, `SetClearMask`. All tiny. `SetMemoryMode` caches the current mode in `ChipData[0]` and returns immediately when unchanged, and preserves registers by pushing what it uses. |
| 4980–5025 | `WaitVerticalSync` with a bounded poll (`MAXPOLL` = 100000) and `GetVSyncState` reading `INPUTSTATUS1` bit 3. |
| 5027–5162 | `SetScreenSplit` (installed as `SetSplitPosition`). |
| 5164–5455 | Clock handling: `SetClock`, `ResolvePixelClock`, `GetPixelClock`, and the numerator/denominator/clock tables — separate tables for true-colour modes because the part runs them at a third of the internal clock. |
| 5457–5477 | `GetCompatibleFormats`. |
| 5479–5568 | `GetCompatibleDACFormats` and `CoerceMode` — the only readily available implementation of mode coercion. |

## CirrusGD5434.i — VGA register conventions

485 lines of register names and access macros, and the pattern generalises to any
index/data VGA part.

- Line 10–20: reserved-memory layout. `MOUSEBUFFERSIZE` = `MAXSPRITEWIDTH *
  MAXSPRITEHEIGHT * 4`, two of those plus two 1KB hardware-sprite buffers plus a misc
  buffer, totalling a 32KB reserved region carved off the top of video RAM. The
  `RESERVEDMEMORY` label is what the card driver subtracts from `MemorySize`.
- Line 24–27: the `ChipData` aliases (`gbi_CurrentMemoryMode`, `gbi_SpriteBank`,
  `gbi_PixelPanning`, `gbi_DACModes`). Do this in your own driver — it makes the code
  readable and keeps you honest about the 16-longword budget.
- Line 30–41: the fixed VGA port offsets (`MISCOUTPUTW` `$3C2`, `INPUTSTATUS1` `$3DA`,
  `PALETTEADDRESS` `$3C8`, `PALETTEDATA` `$3C9`, …), all relative to `RegisterBase`.
- Index/data register banks with `ENUM`/`EITEM` name lists and matching macros:
  sequencer `TSI`/`TSD` `$3C4`/`$3C5` (line 49), graphics controller `GDCI`/`GDCD`
  `$3CE`/`$3CF` (line 102), attribute controller `ATCI` `$3C0` (line 390), CRTC
  `CRTCI`/`CRTCD` `$3D4`/`$3D5` (line 430).
- Three macro flavours per bank, and the distinction matters:
  `SetXX value,index` writes index then data as two byte accesses;
  `SetXXc const,index` writes both as a **single word access** (`move.w
  #value|(index<<8)`), which is faster and atomic; `SetXXw` builds the word in a temp
  register for a variable value. The `c` form only works with compile-time constants.
- `ResetATC` (line 419) — the attribute controller needs its flip-flop reset by reading
  the input status register before each access, a classic VGA gotcha.

`macros.i` in the same directory provides `CALL` (`jsr _LVO\1(a6)`), `PUSH`/`POP`,
`DELAY` (`tst.b $bfe001`) and a recursive `REPEAT` macro.

## What to copy, what to rewrite

**Copy nearly verbatim:** the library skeleton (RomTag, InitTable, Open/Close/Expunge),
the `FindCard` claim loop, the interrupt server shape, `CalculateBytesPerRow`'s jump
table, the `WaitVerticalSync` bounded poll, the `SetMemoryMode` caching idiom, and the
`ChipData` aliasing convention.

**Adapt with care:** `InitCard`'s override section — the *pattern* (call InitChip, then
fix up what the board changes) transfers directly, the specific fixups are yours.
`InitGC`'s pointer-installation block is a good checklist even when every function
behind it differs.

**Rewrite entirely:** everything that touches chip registers — `SetGC`, `SetDAC`,
`SetClock`, the blitter. These are Cirrus-specific. What transfers is the *structure*:
how a `ModeInfo` decomposes into timing fields, how minterms map to raster-op tables,
how clock tables are indexed.

**Don't copy at all if your hardware is not VGA-like.** An FPGA or virtual board with a
simple linear framebuffer and a register-poked mode set needs far less than this: a
monolithic `.card`, `RGBFormats` covering only what you produce, `BIB_INTERNALMODESONLY`
if timings aren't freely programmable, no blitter, and stub `SetMemoryMode`/planar
functions. The bundled examples are a maximal case, not a minimum.
