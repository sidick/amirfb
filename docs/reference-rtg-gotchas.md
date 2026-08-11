<!--
Copyright 2026 Simon Dick
SPDX-License-Identifier: Apache-2.0
Internal reference notes on the Picasso96 RTG stack ABI.
Interface facts (register conventions, struct offsets, DisplayInfo tags/values) were
derived by black-box probing on the guest and from the CC-BY 4.0 Picasso96 SDK
(c) Jens Schoenfeld / Thomas Richter (iComp). No card/chip driver source was authored;
GPL-3 emulator sources (Amiberry picasso96.h/.cpp) were read only as ABI facts. See NOTICE.
-->

# RTG gotchas — hard-won findings from an AmigaOS RetargetableGraphics stack

This is a curated field guide to the non-obvious traps encountered while building an
AmigaOS **RTG** (RetargetableGraphics, Picasso96-compatible) software stack — a
`graphics.library`-patching engine plus a `Picasso96API.library` caller surface —
targeting **Kickstart 3.1 (V40)** and **3.2 (V47)** and tested on the **UAE / Amiberry**
emulator with its emulated **uaegfx** RTG board. RTG on classic AmigaOS has almost no
public API for the interesting parts (mode registration, board scan-out, the render
patch path); most of it is reverse-engineered from the OS internals and the board's
host trap handler. The findings below are the ones that cost the most time and are the
hardest to rediscover from first principles. Each is written to stand alone: registers,
struct offsets, and numeric values are spelled out rather than pointing at code, so this
document is useful to a future project with none of the surrounding repo as context.

Amiga conventions used throughout: all multi-byte values are **big-endian** (Motorola
68k). Register argument passing follows the standard Amiga library ABI (`a0`/`a1` pointer
args, `d0`..`d7` scalar args, library base in `a6`). Library functions are reached via a
negative **LVO** (Library Vector Offset) jump table below the library base.

---

## 1. Patched OS-vector coordinate arguments arrive with a dirty register high word

**Symptom.** A `SetFunction` patch on a `graphics.library` render vector reads a
coordinate argument out of its register and a bounds check silently fails: the op
no-ops, or writes to a wild framebuffer offset. Crucially it works for small coordinates
and breaks for larger ones — e.g. everything at coordinate ≤127 passes, and the same
code with a coordinate of 195 (or 250) draws nothing or corrupts memory. Reading the
full 32-bit register shows garbage in the upper word, e.g. `0x070700C8` where you expected
`0x000000C8` (200).

**Cause.** The Amiga inline-library call macros load a *small immediate* coordinate with a
**16-bit** `move.w #N,dX`, which leaves the register's **upper 16 bits untouched**
(whatever the caller last had there). The compiler only emits the clean 32-bit
`moveq #N,dX` (which sign-extends the whole register) for values **≤127**; values in
**128..32767** get `move.w` and therefore a **dirty high word**. Values loaded from a
variable are usually `move.l` (clean), which is why variable-driven tests can pass while
immediate-driven ones fail. The genuine ROM function reads these arguments as **16-bit**,
so it never sees the garbage — only a patch that naively reads the full 32-bit register is
wrong.

**Fix / workaround.** Mask or sign-extend every coordinate argument **by its ABI-declared
width**, not by the register width:

- **UWORD** (unsigned 16-bit) args — e.g. `WriteChunkyPixels`, `WritePixelArray8`,
  `ReadPixelArray8`, the `…Line8` family, and blit coords `xSrc/ySrc/xDest/yDest/xSize/ySize`:
  read `(int)(v & 0xFFFF)`.
- **WORD** (signed 16-bit) args — e.g. `WritePixel`/`ReadPixel` and general graphics raster
  coordinates (16-bit throughout the OS): read `(int)(WORD)v` so negatives sign-extend too.

Also mask any **deltas** the same way (a `ScrollRaster` dx/dy is a WORD too), and clamp
derived spans so a delta larger than the region cannot write out of bounds.

**Diagnosis tool.** Compile a caller that reproduces the bug with `m68k-amigaos-gcc -S`
and inspect the instruction (`moveq` vs `move.w` vs `move.l`) emitted before each
`jsr aN@(-0xNNN)` — it tells you exactly what width the caller loaded into each register.

---

## 2. Windowed (layered) RTG rendering works without the layers.library patches

**Symptom.** You assume that supporting rendering into *windows* on an RTG screen — with
overlap, obscured backing stores, drag and resize — requires re-implementing Picasso96's
~14 `layers.library` vector patches. That is a large, fiddly surface and appears mandatory.

**Cause / finding.** It is not mandatory for a **CPU (software) renderer**. The key
structural fact that makes it unnecessary: for a window's `RastPort`, `rp->Layer != NULL`
and **`rp->BitMap` is the whole SCREEN bitmap** (your chunky VRAM framebuffer) — not a
window-local bitmap. So every render op can render directly into screen VRAM, clipped to
the window, using only data already hanging off the RastPort and Layer:

- The framebuffer and its dimensions are the whole screen.
- `Layer.bounds.MinX/MinY` is the window origin **in screen/bitmap coordinates** — add it
  to window-relative op coordinates to get bitmap coordinates.
- `Layer.ClipRect` is a **singly-linked** list (`ClipRect.Next`, NOT an exec List). A
  cliprect is **visible** when `ClipRect.obscured == 0`, and its `ClipRect.bounds` are in
  **screen coordinates** → index the framebuffer directly. When `obscured != 0` the
  cliprect is a `SMART_REFRESH` backing-store region with its own `ClipRect.BitMap`.

**Fix / workaround.** For each render op, resolve a target `{fb, bytes_per_row, bpp, w, h,
origin_x, origin_y, layer}` and iterate the layer's cliprects, intersecting the translated
op-rectangle with each cliprect box: render **visible** pieces straight into the screen
framebuffer (screen→buffer delta = 0), and render **obscured** pieces into that cliprect's
chunky backing-store bitmap (delta = `-bounds.Min`). A bare (non-windowed) screen is just
the degenerate case of one whole-bitmap box at origin (0,0).

Two enabling pieces make this complete without any layers patch: (1) patch `AllocBitMap`
so that any allocation whose **friend bitmap's `Planes[0]` lies in board VRAM** returns a
**chunky VRAM** bitmap — this yields both offscreen chunky bitmaps and the SMART backing
stores that layers allocates; and (2) patch `BltBitMap` to be VRAM-aware — `layers.library`
routes its own save/restore blits (and `MoveLayer`/`SizeLayer` for drag/resize) through
`BltBitMap`, so obscured/reveal/drag/resize all flow through your one patched blit. With
those two plus obscured-cliprect rendering, overlapping `SMART_REFRESH` windows, drag, and
resize all work **end-to-end with none of the ~14 layers vectors patched** — confirming
those patches are acceleration/edge-case, not correctness (see gotcha 3).

**Trap to avoid.** Never chain a *layered* VRAM op back to the ROM primitive. The ROM
renders **planar** into the (NULL) `Planes[2..7]` of your chunky bitmap → crash. Once you
have taken over an op for a chunky VRAM target, render it yourself; do not fall through to
ROM. Also note `WindowToFront`/`MoveWindow`/`SizeWindow` are **asynchronous** (Intuition
processes them on its own cycle) — a non-interactive test must `Delay()` before reading the
result.

---

## 3. Not every Picasso96 OS patch is correctness-critical — know the tiers

**Symptom.** Facing the full published Picasso96 patch list (roughly **44 graphics + 14
layers + 6 intuition** vectors), it looks like all of them must be replicated before
anything works, which is daunting and front-loads enormous effort.

**Cause / finding.** Many of those patches exist for **hardware acceleration**, **vsync
timing**, or **less-common feature paths** — all optional for a CPU-rendering RTG. The
minimum correctness set is much smaller. Tiers:

- **Correctness-critical (must patch):** `intuition.OpenScreenTagList` (so screens open on
  RTG modes); `graphics.AllocBitMap` / `FreeBitMap` (so bitmaps land in chunky VRAM); and
  the `graphics` **rendering ops** — fills, text, pixel ops, blits, lines, area-fill, flood,
  scroll. Without these the ROM renders planar into your chunky VRAM → wrong output or crash.
- **NOT required (verified):** **all 14 `layers.library` vectors** — overlapping windows,
  obscured backing stores, drag and resize all work via the `AllocBitMap`-friend VRAM path
  + a VRAM-aware `BltBitMap` + obscured-cliprect rendering (see gotcha 2). These are
  acceleration, not correctness.
- **Acceleration / timing (skip for a CPU renderer):** `WaitTOF` / `WaitBOVP` (board
  vsync), the `LockLayerRom` family (blit serialization). A software renderer doesn't need
  them.
- **Feature / edge-case (implement on demand):** GELs/sprites, double-buffering, pen/palette
  queries, `GetBitMapAttr`, Intuition alerts. Add per target app.

**Fix / workaround.** Build the correctness-critical set first and treat the rest as a
backlog. One useful lever: **patching a low-level blit primitive can transitively cover
higher-level ops.** For example `RectFill` (LVO -306) is *absent* from Picasso96's graphics
patch list because in the ROM it routes through a lower-level primitive (`BltPattern` /
area-fill) that *is* patched; patching the primitive covers the higher op for free. (In our
stack we patch `RectFill` directly, which is equivalent.)

---

## 4. Card scan-out stride comes from BoardInfo->BitMapExtra->Width, not any SetPanning argument

**Symptom.** A displayed RTG image is **sheared diagonally** — each scanline is offset from
the last — even though your render stride and `CalculateBytesPerRow` both agree on the
correct value (e.g. 320). The picture content is right; the geometry is wrong.

**Cause.** The board's `SetPanning` derives the display stride from the **BoardInfo
structure**, not from any argument passed to it. Concretely, the uaegfx `SetPanning`
computes `VirtualWidth = BoardInfo->BitMapExtra->Width`, then
`BytesPerRow = VirtualWidth * BytesPerPixel`, and *that* `BytesPerRow` is the scan-out
stride. If `bi->BitMapExtra` is unset (or stale/garbage), the card scans out at a garbage
stride → shear. Setting `bi->ModeInfo` is **not** enough: `SetGC` seeds
`VirtualWidth = ModeInfo.Width` as a fallback, but `SetPanning` immediately **overwrites**
it from `BitMapExtra`.

**Fix / workaround.** Any code that drives the card's display sequence
(`SetGC → SetColorArray → SetPanning → SetSwitch → SetDisplay`) MUST point
`bi->BitMapExtra` at a struct whose `Width`/`Height` equal the intended **virtual bitmap
size** *before* calling `SetPanning`. When driving the card directly (bypassing
Intuition/P96), allocate a `BitMapExtra` with the right `Width`/`Height` and store its
pointer in `BoardInfo`.

Note the real register conventions (the typedef must match — an invented extra arg here
also corrupts the stride):

- `SetGC(a0=BoardInfo, a1=ModeInfo, d0=border)` — reads Width/Height/Depth/Flags from ModeInfo.
- `SetPanning(a0=BoardInfo, a1=Memory, d0=Width, d1=XOffset, d2=YOffset, d3=MaxX, d7=RGBFormat)` —
  `d3` **does** exist and is always populated (live-traced, issue #65, amirfb project:
  `d3=799` at `Width=800`, `d3=639` at `Width=640` — `Width - 1` in both cases, i.e. the
  bitmap's rightmost valid column, not a stride or height). This page previously said
  "no stride/d3 argument; do not invent one" — that conflated two separate claims: `d3`
  not being *the source of the stride* is still correct (the stride genuinely comes from
  `bi->BitMapExtra->Width` regardless, per this gotcha's own fix above), but `d3` is a
  real, populated argument all the same. Don't read the "invented extra arg" warning
  above as "d3 doesn't exist" — it's the arg your driver reads for stride that must
  match the real ABI, and stride was never d3's job to begin with.

---

## 5. The 32-bit DAC scans out R8G8B8A8 (RGBA), not A8R8G8B8 — wrong format is a black screen

**Symptom.** A truecolor (32-bit) RTG screen displays **completely black**, yet the
framebuffer in VRAM is **byte-for-byte correct** for the format you think you're using — a
memory dump matches your encoder exactly. No render error, no crash; just black.

**Cause.** The emulated uaegfx board's 32-bit display mode (RTG DisplayID `0x..1302`, named
"32bit RGBA") scans out **`RGBFB_R8G8B8A8`** — a red pixel is bytes `FF,00,00,00` (R,G,B,A).
It does **not** scan out `A8R8G8B8` (`00,FF,00,00`). A framebuffer encoded as `A8R8G8B8` is
internally consistent but the DAC cannot display it → black. (An `A8R8G8B8` *locked bitmap*
is a separate matter — any format is allocatable for offscreen use; this gotcha is about the
**display scan-out** format specifically.)

**Fix / workaround.** Match the board's actual DAC format on **both** the render-encode side
**and** the `SetPanning`/`SetGC` `RGBFTYPE`: use `R8G8B8A8` for the 32-bit display mode.
Rule of thumb: **a black truecolor screen with correct VRAM is a wrong scan-out format, not
a render bug.** The format code lives in the **low 16 bits** of the DisplayID (not the low
12): `0x1302` = 32-bit R8G8B8A8, `0x1100` = 16-bit R5G6B5PC, `0x1000` = 8-bit CLUT.

**Related trap — ViewPort DHeight is 0 for foreign truecolor modes.** Intuition leaves
`ViewPort->DHeight == 0` for a 24/32-bit foreign-mode screen (`DWidth` is correct, and
`Screen->Height` / `BitMap->Rows` are correct — only `vp->DHeight` is 0). Board-programming
code that reads `vp->DHeight` will program the card with **height 0** → the board logs a
`320x0x32` switch → **black screen** (16-bit is unaffected because its `DHeight` is nonzero).
Derive the display width/height from the **VRAM screen bitmap** (`BytesPerRow / bpp`, `Rows`),
never from the ViewPort.

---

## 6. DTAG_DIMS nominal/overscan is stored in colorclock ticks, not pixels

**Symptom.** After injecting a display mode into the graphics database, every injected mode
reports the **wrong** width/height — typically the *template's* size (e.g. all modes report
240 tall regardless of their real height). Patching the DIMS header's OSCAN extent (record
offset `+0x2C`, which really *is* in pixels) doesn't fix it.

**Cause.** In the graphics private `DisplayInfoRecord`, the **`DTAG_DIMS` nominal/overscan
extents are stored as colorclock TICKS, not pixels**: `tick = pixels * Resolution - 1`,
where `Resolution` is the `DTAG_DISP` ticks-per-pixel value at record offset `+0x52`.
`GetDisplayInfoData(DTAG_DIMS)` **divides** the tick by `Resolution` to produce the pixel
`Nominal` it returns (and likewise for every overscan rectangle). That returned `Nominal` is
exactly what `p96GetModeIDAttr(WIDTH/HEIGHT)` reads. The header OSCAN field at `+0x2C` is a
*different* value that graphics does **not** use for DTAG_DIMS, which is why patching it alone
changes nothing.

**Fix / workaround.** There are **three** identical `{Xtick, Ytick}` groups in the DIMS body
that must all be patched, at record offsets **0x98/0x9C, 0xA8/0xAC, 0xB8/0xBC** (body
`+0x14/+0x24/+0x34`, `0x10` stride). Write each as `pixels * Resolution - 1`. Also **scale the
DISP `Resolution` with the width** so the ticks stay bounded (they must not overflow the
UWORD-ish range): `Resolution = round(14080 / width)`, which reproduces the canonical Amiga
lores/hires ladder — 320→44, 640→22, 800→18, 1280→11. Because graphics divides the tick by
**your written** Resolution, a mismatched Resolution silently rescales the reported size (a
stale 44 on a 640-wide mode would report 320). Reference tick values captured from real
Picasso96 V47 modes, all matching `pixels*Resolution-1` exactly:

| Mode | Resolution | Xtick | Ytick |
|------|-----------|-------|-------|
| 320x200 | 44 | 0x36FF | 0x225F |
| 320x240 | 44 | 0x36FF | 0x293F |
| 640x480 | 22 | 0x36FF | 0x293F |
| 800x600 | 18 | 0x383F | 0x2A2F |

---

## 7. SetFunction patch removal is a chain hazard — detect SetMan, else only remove if top-of-chain

**Symptom.** Removing your `graphics`/`intuition`/`layers` patches on expunge (or reconfig)
corrupts the OS vector chain and crashes or misbehaves — because *another* patch was layered
on top of yours after you installed, and blindly restoring the saved "old" function throws
away that other patch.

**Cause.** `SetFunction` patches **chain**: each patch saves the previous target and installs
its own stub at the LVO. If patch B installs on top of your patch A, the live LVO now points at
B, and B's saved-old points at A. If A then restores its saved-old, the LVO jumps straight past
B (clobbering it). You cannot safely restore unless you are still the top of the chain.

**Fix / workaround.**

- **Detect SetMan** (a patch-stack manager). Under `Forbid()`/`Permit()` (the port list is
  volatile), check `FindPort("SetMan") != NULL`. If **present**, `SetFunction` install *and*
  remove is safe at any time — SetMan re-splices any patch layered over yours onto whatever
  function you restore.
- If SetMan is **absent**, only remove a patch when you are **still top-of-chain**: read the
  live LVO target (the `JMP` at `libbase - lvo`) and restore your saved-old **only if it still
  points at your own stub**. Otherwise **leave the patch installed** (removing it would clobber
  the patch above), mark it unremovable, and keep the library **resident** (expunge must refuse).

**Always:** install and remove under `Forbid()`/`Permit()`; make patch stubs
position-independent; and **never free a stub** that might still be in a chain — allocate stubs
(and any injected DisplayID structures) from a permanent pool that outlives the library.

---

## 8. Injecting RTG DisplayIDs into the KS3.1/3.2 graphics database is the RE crux — there is no add-API

**Symptom.** You have all the DisplayInfo data for your RTG modes but there is **no documented
call** to register a new display mode into the OS display database on KS3.1/3.2/3.3. The public
`FindDisplayInfo` / `NextDisplayInfo` / `GetDisplayInfoData` LVOs are read-only queries; there is
no `AddDisplayMode`.

**Cause / finding.** There genuinely is no public (or private) add-API. Picasso96 adds **real
records directly** to graphics' **private** display database — confirmed because after
registration the Find/Next/Get LVOs still point at ROM (P96 does **not** `SetFunction`-intercept
them). So a compatible stack must build and link the database structures itself. Key
reverse-engineered facts (KS3.1 graphics V40, structurally identical on 3.2/V47):

- The DB **root** is `*(GfxBase + 0x0196)`. It is two-level: root → a **doubly-linked list of
  MONITOR nodes**; each monitor node → a **doubly-linked list of `DisplayInfoRecord`s**.
  `FindDisplayInfo` returns a record pointer as its handle.
- **The DB monitor node is NOT a `MonitorSpec`.** It is a compact custom graphics-internal
  header: `+0` next, `+4` prev, `+8` first record, `+0xC` root, `+0x10` monitor id, `+0x14`
  type2, `+0x18` pointer to a per-monitor **MonitorInfo** block. The head at `root+0x08` is the
  head monitor node of a NULL-terminated doubly-linked chain — **insert manually after the head;
  do NOT use `AddTail`** (AddTail reads node+8 as `lh_TailPred` and corrupts the chain).
- Per **resolution** you build/link **four** objects: (1) a real `MonitorSpec` via
  `GfxNew(MONITOR_SPEC_TYPE)` — the ONLY ROM-address-dependent piece (it carries ROM callbacks),
  so create it at runtime, never template it; (2) the compact **DB monitor node** (linked into
  `GfxBase+0x196`); (3) the per-monitor **MonitorInfo** block at node `+0x18` (`DTAG_MNTR`
  `0x80002000`; its first body long, `Mspc`, points at the MonitorSpec); (4) **N per-format
  `DisplayInfoRecord`s** (one per pixel format the board supports).
- The **DisplayID scheme** (uaegfx) is `0x50RR_FFFF`: a per-resolution monitor base id in the
  high word (`0x5000`, `0x5001`, …) and the **format in the low word** — `0x1000` = 8-bit CLUT,
  `0x1100` = 16-bit R5G6B5PC, `0x1302` = 32-bit R8G8B8A8. So each resolution registers **3
  records** (the board's three formats).
- The `DisplayInfoRecord` is **byte-identical** native vs Picasso96. Its `0x3C` header is
  `+0` Succ, `+4` Pred, `+0xC` parent, `+0x10` DisplayID key, `+0x18` ptr to DISP block, `+0x2C`
  OScan, followed by a QueryHeader-chained `DTAG_DISP` (RGB bits + PropertyFlags) / `DTAG_DIMS`
  (see gotcha 6) / `DTAG_NAME` / **`DTAG_VEC`**. The `DTAG_VEC` (`0x80004000`) Data pointing at
  RTG driver code is the piece a plain monitor file lacks — it is *why* CGX/P96 need custom
  records rather than a stock monitor file.
- `PropertyFlags` is a **version tunable**: `0x00100380` on V40 (DBUFFER | DRAGGABLE | IS_WB |
  GENLOCK; note `IS_FOREIGN` `0x80000000` is NOT set), `0x02104380` on V47.
- Find/Next take **no semaphore** (they read lock-free), so registration serializes via a plain
  **`Forbid()`/`Permit()`** pointer surgery — there is no DB semaphore to take.

**Fix / workaround.** Build the record/node/MonitorInfo structures from templates (they are pure
and host-testable); source only the `MonitorSpec` from `GfxNew` at runtime for its ROM callbacks;
link everything under `Forbid()`. Re-derive the `0x196` root and node layout per OS version (they
are structurally identical across 3.1/3.2, differing only in absolute addresses, ROM callback
pointers, and the `PropertyFlags` value).

---

## 9. Ship two libraries: a fixed-name caller lib and an OWN-named engine (not rtg.library)

**Symptom.** It is tempting to reimplement `rtg.library` under its real name and match its LVO
map. That puts you permanently on the hook for an undocumented, private LVO layout and risks
colliding with the stock stack.

**Cause / finding.** The stock Picasso96 dependency graph (verified via `strings` on the guest
binaries) is: `Picasso96API.library` opens `Picasso96/rtg.library` (caller → engine);
`rtg.library` loads card drivers from `LIBS:picasso96/<name>.card` and calls them via
`FindCard`/`InitCard` + `BoardInfo` function pointers. Critically, **`BoardInfo` has
`ExecBase`/`UtilBase`/`CardBase`/`ChipBase` but NO `RtgBase`** — drivers reach engine services
through `BoardInfo` pointers, **never by opening the engine by name**. So the engine's name is
free: only the API library and the (replaceable) `Devs/Monitors/uaegfx` monitor loader ever name
the engine.

**Fix / workaround.** Ship **two** libraries mirroring the code split:

1. **`Picasso96API.library`** — the caller/API surface. Its name is **fixed** (apps literally
   `OpenLibrary("Picasso96API.library")`), so it is an ABI requirement; in a full deployment you
   replace the stock one.
2. **An engine library with your OWN permanent name** (explicitly **NOT `rtg.library`**) and a
   **private, self-defined interface**. Only your own `Picasso96API.library` opens it, by your
   name, so you never need to match the real `rtg.library`'s unknown LVO map or name.

Because the stock `Devs/Monitors/uaegfx` loader opens `rtg.library` and calls *its* private LVOs
to register a board, it cannot drive your own-named engine — so **you own the boot/init loader**:
ship a tiny loader that opens **your** engine and calls **your** board-setup entry
(`rtg_board_create(card, tooltypes)` → loads `LIBS:picasso96/<name>.card` via `FindCard`/`InitCard`).
The stock `uaegfx.card` is reused unchanged (BoardInfo pointers only). This makes the differential
"new-lib alongside stock" test pattern the **permanent** design rather than a test hack. (An
optional later refinement: have the engine construct the `Picasso96API.library` compat surface
*virtually* at runtime via `MakeLibrary()` + `AddLibrary()` instead of a separate disk file.)

---

## 10. Prefs/ScreenMode divide-by-zero (guru 80000005) on freshly GfxNew'd MonitorSpecs

**Symptom.** Selecting one of your injected RTG modes in **Prefs/ScreenMode** gurus with
**`80000005`** (a divide-by-zero). `GetDisplayInfoData`, the mode list, and even `OpenScreen`
all work fine — only ScreenMode crashes, and only when it tries to show the mode's refresh rate.

**Cause.** A per-resolution `MonitorSpec` created with `GfxNew(MONITOR_SPEC_TYPE)` has its
raster-timing fields left **zero**: `total_rows`, `total_colorclocks`, `ratioh`, `ratiov`.
ScreenMode reads the `MonitorSpec` **directly** (via the `DTAG_MNTR` `Mspc` pointer) to compute
the refresh rate, and **divides** by `total_colorclocks` / `total_rows` → divide-by-zero. (The
`DTAG_MNTR` *block* carries nonzero template values, which is why `GetDisplayInfoData` itself
never crashes and the mode list / OpenScreen are fine — only the direct MonitorSpec read hits the
zeros.)

**Fix / workaround.** After `GfxNew`, fill the MonitorSpec timing with the nominal values stock
uaegfx carries. Guest-verified values for 320x240: `ratioh = ratiov = 16`, `total_rows = 248`
(≈ height + 8), `total_colorclocks = 254`. Populate these per-mode. Deliberately **leave**
`MSB_REQUEST_SPECIAL` / `ms_Special` unset so nothing dereferences a `SpecialMonitor` you don't
provide. After this, ScreenMode selects your modes and shows a plausible refresh (e.g.
56 Hz / 13.88 kHz).

---

## 11. Default text/standard overscan comes from graphics' EXTERNAL overscan-prefs, not the DisplayInfo record

**Symptom.** An Intuition screen opened on your injected mode with the *default* (text)
overscan comes out a hair **under** nominal — e.g. Prefs/ScreenMode's "Visible Size" reads
**1006x755** for a 1024x768 mode (stock uaegfx reads exactly 1024x768). Apps that pass explicit
`SA_Width`/`SA_Height` get exactly what they ask; only the mode-default path is off, by ~2%.

**Cause.** `graphics.library` computes the default `DimensionInfo.TxtOScan` / `StdOScan` as
`standard_extent / Resolution`, where the "standard Amiga display" is **14080 x 10560 colorclock
ticks** — with **no cap**. For non-4:3 modes whose exact Resolution is fractional (1024 wants
13.75, but Resolution is an integer), this always under- or over-shoots by ~2%. Crucially, this
value lives in graphics' **per-DisplayID overscan-preferences state**, which is populated by the
proper mode-registration path (or Prefs/Overscan) — **not** in the DisplayInfoRecord. Proof: an
injected record that is **byte-identical to stock's** (same Resolution, tick groups, OSCAN_MAX,
PropertyFlags, SpriteResolution, PixelSpeed) still yields graphics' computed default, and graphics
even resets the injected record's `OSCAN_MIN` (`+0x28`) to 0 while stock's stays `0xFFFFFFFF`.
Confirmed red herrings (all reverted): choosing a Resolution to force a cap (graphics doesn't cap),
`SpriteResolution = Resolution`, the MonitorSpec `ratioh`/`ratiov`/`total_rows`, and the V47
`PropertyFlags`.

**Fix / workaround.** It is **not fixable from the record**. The proper fix is to register
**overscan preferences** for your DisplayIDs through graphics' (undocumented) overscan mechanism —
the same state the stock registration path populates — so graphics returns the nominal size like
stock. This is **deferred** because the mechanism is undocumented; impact is limited to the
mode-default overscan (~2%), and explicit-size screen opens are already exact.

---

## 12. Opening a 16-bit Intuition RTG screen crashes in the title-bar render (unresolved)

**Symptom.** Opening a **16-bit (truecolor) Intuition** screen crashes: an **illegal
instruction / wild jump to address `0x62`** with a **trashed stack** (`A7 ≈ 0x3AA`, `A6`/`A3` in
low RAM; alert `D6 = 80000003`, an address error). The crash happens **before** the board display
sequence — `SetSwitch(...x16)` is never logged. An **8-bit** Intuition screen with the identical
setup is stable, and **direct** truecolor drawing (no Intuition chrome — e.g. a test that paints
straight into a truecolor bitmap) works fine. The same fault underlies Prefs/ScreenMode's stalled
16-bit test card (its color bars render corrupted — a thin vertical RGBW strip instead of
horizontal bars — and its countdown box never appears).

**Cause (partial).** The fault is in the **truecolor render path triggered while Intuition draws
the screen title bar** into the 16-bit bitmap, *before* your display sequence runs. That is why a
direct-draw truecolor test (no title bar) passes but any real Intuition screen (which renders a
title bar) dies. **Ruled out by inspection:** the render primitives compute bpp=2 (16-bit)
addresses correctly; the target-resolution code derives the right 16-bit bpp/stride; and the board
render vectors (`FillRect`/`BlitTemplate`/… → the `*Default` renderers) are all wired non-NULL.
The exact triggering op is not yet identified — it needs runtime tracing, but the emulator's
built-in debugger **wedges the IPC socket** and can't be used. The way in is op-by-op
instrumentation: a persistent "last op" marker readable from memory after the crash, to name the
exact op, then fix its truecolor path. **Status: unresolved** — the highest-leverage open item, as
it blocks all Intuition-driven 16-bit RTG use.

**Adjacent facts (confirmed while investigating).** On RTG screens: **`WaitTOF`/vblank works**
(ruled out as the ScreenMode-test stall cause — a countdown timer would still tick). **Keyboard
input IS delivered** to an active window (a test received a `VANILLAKEY`), but **mouse-button
events are NOT** (`IDCMP_MOUSEBUTTONS` never arrives) — Intuition routes button events to the
window under the **pointer**, and the sprite/pointer path is stubbed, so pointer position isn't
tracked and clicks don't land. Mouse-on-RTG therefore needs the pointer/sprite path implemented
separately.

**Related — reprogram the board idempotently.** Intuition calls `MrgCop` on **every** display
re-think (window refresh, pointer move, depth arrange), so an RTG-screen bind that re-runs the full
`SetGC`/`SetSwitch`/`SetDisplay` sequence on every `MrgCop` call makes an interactive screen
**flicker**. Cache the last programmed `(fb, w, h, fmt)` and reprogram only on an actual change (or
after a `KillView` switched the board off), not on every call.
