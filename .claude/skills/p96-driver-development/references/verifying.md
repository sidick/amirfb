# Verifying against the library binary

When the wiki, the headers and a shipping driver disagree, `rtg.library` itself is the
arbiter. This takes about ten minutes and needs no Amiga. It is how the `SetPanning`
height question in `functions-core.md` was settled.

Use it whenever a register assignment, a struct offset, or "does this version actually
pass that argument" is in doubt.

## 1. Identify the library

```bash
strings -a rtg.library | grep -i '\$VER'
# $VER: rtg.library 43.760 (18.12.2025)     <- this one is from P96 3.6.2
```

The RomTag carries the real `LIB_VERSION`. Find the `0x4AFC` matchword whose following
longword points back at itself, then read `rt_Version` at +10 and `rt_Name`/`rt_IdString`
at +14/+18:

```
rt_Version  = 43
rt_Name     = 'rtg.library'
rt_IdString = 'rtg.library 43.760 (18.12.2025)'
```

Note the gap between the P96 *release* number and the library *version*: **P96 3.6.2
ships rtg.library V43**, not V44 or V45 as parts of the wiki imply. Scanning for `0x4AFC`
produces false positives in data; the self-pointer test rejects them.

Record the exact version in whatever you conclude — the answer may differ between
builds, and "the library does X" is only a claim about the build you looked at.

## 2. Parse the hunk file

Amiga libraries are HUNK executables. The header is `HUNK_HEADER` (0x3F3), then a
null-terminated list of resident library names, then **table_size, first_hunk,
last_hunk**, then one longword size per hunk. Getting that field order wrong is the
usual first mistake.

Then walk the hunks: `HUNK_CODE` 0x3E9 and `HUNK_DATA` 0x3EA carry a longword length
followed by that many longwords; `HUNK_BSS` 0x3EB carries only a length; `HUNK_RELOC32`
0x3EC, `HUNK_RELOC32SHORT` 0x3FC, `HUNK_SYMBOL` 0x3F0 and `HUNK_DEBUG` 0x3F1 must be
skipped correctly; `HUNK_END` 0x3F2 advances the hunk index. Mask hunk type words with
0x3FFFFFFF — the top bits are memory flags.

Sizes are in **longwords**, not bytes.

## 3. Compute the BoardInfo field offset

Parse `boardinfo.i` and simulate the `STRUCTURE`/`APTR`/`ULONG`/`UWORD`/`STRUCT` macros.
The assembler version is safer than the C header because it is explicitly packed — no
alignment guesswork. Sizes: `BYTE`/`UBYTE` 1; `WORD`/`UWORD`/`SHORT`/`BOOL`/`RPTR` 2;
`LONG`/`ULONG`/`APTR`/`CPTR`/`BPTR`/`BSTR`/`FLOAT` 4. Constants you will need:
`LN_SIZE` 14, `IS_SIZE` 22, `SS_SIZE` 46, `MLH_SIZE` 12, `MLN_SIZE` 8, `MAXMODES` 5.

Sanity check: every function pointer must land on an even offset. If you get odd
offsets, your parser is wrong, not the header.

## 4. Find the call sites

`rtg.library` calls a driver function by loading the pointer and jumping through it. The
common form is `movea.l offset(An),a0` — opcode `0x2068 | (Ax<<9) | An`, followed by the
16-bit displacement. So scan the code hunk for your offset as an extension word at even
positions and check the preceding opcode:

```python
if (prev & 0xF1F8) == 0x2068:   # movea.l (d16,An),Ax
if (prev & 0xF1F8) == 0x2028:   # move.l  (d16,An),Dx
if (prev & 0xFFF8) == 0x4EA8:   # jsr     (d16,An)
```

Six hits for one offset is normal — P96 calls most functions from several paths.

## 5. Disassemble and read the register state

`pip install capstone` gives working m68k support (`CS_ARCH_M68K`,
`CS_MODE_BIG_ENDIAN | CS_MODE_M68K_030`).

m68k is variable-length, so linear disassembly desyncs. To get a clean window *before* a
known address, try every even start offset going back and keep the first stream that
lands exactly on your target address.

Reading forward from the call site is easier, and is usually all you need: the arguments
are set up between loading the pointer and the `jsr`. Watch for the pointer being
stashed on the stack and reloaded into a different register just before the call, and
for `move.l d7,-(a7)` shifting every subsequent stack displacement by 4.

## 5a. Prefer a layout-independent search when comparing releases

If you want to compare several library versions and can't be sure the struct offsets
match, don't search on the BoardInfo offset — search on the *arguments*. Distinctive
source operands make excellent anchors. For `SetPanning`, scanning for
`move.w (0x2a,An),Dx` (opcode mask `(op & 0xF1F8) == 0x3028`, extension word `0x002A`)
finds the `BitMapExtra.Height` read directly, and the surrounding window then shows both
the BoardInfo offset in use and the destination register. That approach found the same
call in three releases without assuming anything about either struct.

## 6. Cross-check before believing it

A register mapping is only convincing if the source operands make sense. In the
`SetPanning` case the arguments came from a `BitMapExtra`, and every offset matched the
struct exactly:

| Operand seen | Offset | Field |
|---|---|---|
| `$1c(a4)` → `a1` | 0x1c | `RenderInfo.Memory` |
| `$24(a4)` → `d7` | 0x24 | `RenderInfo.RGBFormat` |
| `$28(a4)` → `d0` | 0x28 | `Width` |
| `$2a(a4)` → `d3` | 0x2a | `Height` |

Two further confirmations turned up in the same disassembly: `move.w d2,$664(a3)` is the
library writing `gbi_YSplit` (offset 1636 = 0x664), and `move.w $566(a3),d0` /
`move.w $568(a3),d1` is it reading `gbi_XOffset` / `gbi_YOffset` (566, 568). Three
independent agreements between the computed layout and the binary is enough to trust
both.

If your computed offsets *don't* line up with anything sensible, stop and fix the
offsets before drawing conclusions.

## Verified BoardInfo offsets

Computed from `boardinfo.i` as shipped in the **P96 3.6.0** developer archive, and
cross-checked against the `rtg.library` binaries from **P96 3.4.0 (43.538), 3.5.0
(43.701) and 3.6.2 (43.760)**. All three load `bi->SetPanning` from the same offset
0x12A, so the `BoardInfo` layout is **stable across at least 3.4.0 to 3.6.2**. Confirmed
field offsets seen directly in the disassembly: `gbi_SetPanning` 0x12A, `gbi_RGBFormat`
0x232, `gbi_XOffset` 0x566, `gbi_YOffset` 0x568, `gbi_YSplit` 0x664.
Useful for reading any P96 disassembly.

| Field | Dec | Hex |
|---|---|---|
| `gbi_RegisterBase` | 0 | 0x000 |
| `gbi_MemoryBase` | 4 | 0x004 |
| `gbi_MemoryIOBase` | 8 | 0x008 |
| `gbi_MemorySize` | 12 | 0x00C |
| `gbi_BoardName` | 16 | 0x010 |
| `gbi_CardBase` | 52 | 0x034 |
| `gbi_ChipBase` | 56 | 0x038 |
| `gbi_ExecBase` | 60 | 0x03C |
| `gbi_UtilBase` | 64 | 0x040 |
| `gbi_BoardType` | 170 | 0x0AA |
| `gbi_Flags` | 186 | 0x0BA |
| `gbi_SoftSpriteFlags` | 190 | 0x0BE |
| `gbi_ChipFlags` | 192 | 0x0C0 |
| `gbi_CardFlags` | 194 | 0x0C2 |
| `gbi_RGBFormats` | 200 | 0x0C8 |
| `gbi_PixelClockCount` | 254 | 0x0FE |
| `gbi_SetSwitch` | 282 | 0x11A |
| `gbi_SetColorArray` | 286 | 0x11E |
| `gbi_SetDAC` | 290 | 0x122 |
| `gbi_SetGC` | 294 | 0x126 |
| `gbi_SetPanning` | 298 | 0x12A |
| `gbi_CalculateBytesPerRow` | 302 | 0x12E |
| `gbi_CalculateMemory` | 306 | 0x132 |
| `gbi_GetCompatibleFormats` | 310 | 0x136 |
| `gbi_SetDisplay` | 314 | 0x13A |
| `gbi_SetMemoryMode` | 330 | 0x14A |
| `gbi_WaitVerticalSync` | 346 | 0x15A |
| `gbi_WaitBlitter` | 354 | 0x162 |
| `gbi_FillRect` | 382 | 0x17E |
| `gbi_BlitRect` | 398 | 0x18E |
| `gbi_SetSprite` | 518 | 0x206 |
| `gbi_SetSpritePosition` | 522 | 0x20A |
| `gbi_ModeInfo` | 558 | 0x22E |
| `gbi_RGBFormat` | 562 | 0x232 |
| `gbi_XOffset` | 566 | 0x236 |
| `gbi_YOffset` | 568 | 0x238 |
| `gbi_Border` | 572 | 0x23C |
| `gbi_CLUT` | 578 | 0x242 |
| `gbi_MouseX` | 1382 | 0x566 |
| `gbi_MouseImage` | 1390 | 0x56E |
| `gbi_ChipData` | 1418 | 0x58A |
| `gbi_CardData` | 1482 | 0x5CA |
| `gbi_MemorySpaceBase` | 1546 | 0x60A |
| `gbi_YSplit` | 1636 | 0x664 |
| `gbi_MaxPlanarMemory` | 1638 | 0x666 |
| `gbi_SIZEOF` | 2442 | 0x98A |

Offsets are stable across the 3.x headers for the early fields but **not** for later
ones — different driver-bundled `boardinfo.h` copies have different tails. Recompute
from the header that matches the library you are examining.
