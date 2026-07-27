# Writing P96 drivers in C, and build setup

Assembly is the traditional choice and both bundled examples are assembly, but real
drivers have been written in C. The obstacles are all about calling convention.

## Contents

- [Register arguments](#register-arguments)
- [The register-preserving problem](#the-register-preserving-problem)
- [No globals — really](#no-globals--really)
- [Library skeleton in C](#library-skeleton-in-c)
- [Opening the chip driver from C](#opening-the-chip-driver-from-c)
- [Build environment](#build-environment)
- [Testing without hardware](#testing-without-hardware)

---

## Register arguments

Every function reached through a `BoardInfo` pointer takes its arguments in specific
registers. `boardinfo.h` already declares the whole struct with the right annotations,
using macros that adapt to the compiler:

```c
#ifdef __GNUC__
  #define ASM
  #define __REGD0(x) x __asm("d0")
  ...
#else
  #define ASM __asm
  #define __REGD0(x) register __d0 x
  ...
#endif
```

So a driver function written in C mirrors the declaration in the struct:

```c
void ASM SetGC(__REGA0(struct BoardInfo *bi),
               __REGA1(struct ModeInfo *mi),
               __REGD0(BOOL border))
{
    ...
}
```

Two consequences worth stating plainly:

- **Argument order in the C prototype is irrelevant** — the register annotations decide
  everything. Copy the declaration out of `boardinfo.h` rather than retyping it, because
  the register assignments are not consistent between functions (`SetPanning` uses
  `d0`, `d1`, `d2`, `d4`, `d7`, skipping `d3`).
- If your compiler doesn't support register parameters, you need assembly stubs that
  shuffle registers onto the stack.

## The register-preserving problem

`SetMemoryMode` and `SetWriteMask` are called from inside rtg.library's blitting inner
loops and **must preserve every register**, including the ones compilers treat as
scratch (`d0`, `d1`, `a0`, `a1`). No mainstream C compiler will do that for you.

**In practice this usually does not arise.** On a board with a linear framebuffer, no
apertures and no VGA planar support, all four of `SetMemoryMode`, `SetWriteMask`,
`SetClearMask` and `SetReadPlane` have nothing to do. An empty C function compiles to
`rts` and clobbers nothing, so the contract is satisfied for free — which is why none of
the three modern drivers surveyed in `real-world-drivers.md` has a wrapper. Install the
empty functions rather than leaving the pointers null, and move on.

Don't take that on trust, though: it holds because `-O2` compiled a trivial body down to
a bare `rts`, which is incidental to the source being empty rather than anything the
compiler promises. A driver that relies on it should confirm with
`m68k-amigaos-objdump -d` that the generated code really does touch no registers.

You need the wrapper only when one of these two functions has a **real body** — multiple
apertures to switch, or genuine VGA plane masking. Then:

```
_SetMemoryModeStub:
        movem.l d0-d1/a0-a1,-(sp)
        jsr     _SetMemoryModeC
        movem.l (sp)+,d0-d1/a0-a1
        rts
```

and install the stub's address in `bi->SetMemoryMode`. Note the C body must not return
a value through `d0`, since you are about to restore it — both functions are `void`, so
this works out.

Symptoms of getting this wrong are nasty precisely because they are intermittent:
blits corrupt only in certain depth/window combinations, and only once the CPU cache
and the compiler's register allocation line up unfavourably.

## No globals — really

The same driver image can be loaded once and serve two identical boards. Anything
stored in a C global or `static` is shared between them, which produces failures that
look like random corruption when the second board appears.

Per-board state → `bi->CardData[16]` or `bi->ChipData[16]` (plus `CardFlags` /
`ChipFlags`). In C, a common approach is to overlay a struct:

```c
struct MyCardPrivate {
    ULONG  savedControl;
    APTR   spriteBuffer;
    UWORD  currentMemoryMode;
    /* ... must fit in 16 longwords = 64 bytes */
};
#define PRIV(bi) ((struct MyCardPrivate *)((bi)->CardData))
```

Sixty-four bytes is not much. If you need more, allocate a block in `InitCard` and keep
only the pointer in `CardData[0]`.

Per-*driver* state (as opposed to per-board) can go in your library base — extend
`struct CardBase` / `struct ChipBase` and size `InitTable`'s first entry accordingly.
That is where the assembly examples put `ExecBase`, `ExpansionBase` and the seglist.

Also remember **`a6` is not your library base** inside the BoardInfo callbacks — though
it *is* in `FindCard`, `InitCard` and `InitChip`, which are ordinary library vectors. The
standard fix is to store your base in `bi->CardBase` (or `bi->ChipBase`) during
`InitCard` and read it back in every callback; see `real-world-drivers.md`. In C that means
you cannot rely on the usual `SysBase`/library-base machinery — take `ExecBase` and
`UtilBase` from `bi`. With SAS/C, `__USE_SYSBASE` and explicit base variables; with
GCC, avoid `-fbaserel` assumptions inside callbacks or make sure `a4` is set up by your
own prologue.

## Library skeleton in C

No assembly file is required for this part — the RomTag and function table can be
plain C, either as a `const struct Resident` or as inline asm in the C file. Both idioms
are shown with working code in `real-world-drivers.md`.

Whatever the language, the driver is a normal Amiga library:

- `RomTag` with `RTF_AUTOINIT`, `NT_LIBRARY`, pointing at `InitTable`
- `InitTable` = { library base size, `funcTable`, `dataTable`, `initRoutine` }
- `funcTable` = `Open`, `Close`, `Expunge`, `Null`, **then the extra vectors**, then `-1`
  - card: `FindCard`, `InitCard` (landing at −0x1e and −0x24)
  - chip: `InitChip` only (landing at −0x1e)
- `dataTable` with `INITBYTE`/`INITWORD`/`INITLONG` initialisers for `LN_TYPE`,
  `LN_PRI`, `LN_NAME`, `LIB_FLAGS`, `LIB_VERSION`, `LIB_REVISION`, `LIB_IDSTRING`
- standard `Open`/`Close`/`Expunge` with `LIB_OPENCNT` and `LIBB_DELEXP` handling

Conventions from the bundled examples: the card library is named `<Name>.card` with
`LN_PRI` −50; the chip library `<Name>.chip` with `LN_PRI` −60 (nothing searches the
library list for it, so it sits behind everything else). The chip driver's `funcTable`
carries exactly one extra entry, commented in the original as the only externally
visible function. Chip drivers are opened by path: `picasso96/<Name>.chip`.

## Opening the chip driver from C

`InitCard` opens the chip library and calls its single vector. The bundled headers give
you three ways in:

- `clib/Picasso96_chip_protos.h` — `BOOL InitChip(struct BoardInfo *bi);`
- `inline/Picasso96_chip.h` — GCC inline stub calling offset −30 with `bi` in `a0` and
  `ChipBase` in `a6`
- `pragma/Picasso96_chip_lib.h` / `pragmas/Picasso96_chip_pragmas.h` — SAS/C, DICE,
  Aztec, Maxon, Storm pragmas (`#pragma libcall ChipBase InitChip 1e 801`)

Include `proto/Picasso96_chip.h` and let it pick the right one, and declare
`struct ChipBase *ChipBase`.

## Build environment

The upstream recommended setup (from the wiki) assumes SAS/C and SMake:

1. Create a `Picasso96Develop` directory and `assign p96:` to it.
2. Unpack both `P96CardDevelop.lha` and `P96Develop.lha` there.
3. Install current PhxAss and PhxLnk from Aminet.
4. Copy `sc/env/smake.def` into `SC:ENV` for the default translation settings, or add
   the equivalent flags to your own makefile.
5. In `p96:HardWare`'s SMakeFile, use `P96:Include` in place of `P96:PublicInclude`, and
   narrow `all:` to the targets you actually have sources for.

Other toolchains work with adjustments. The bundled `Examples/Makefile` shows a
GCC/ADE-style invocation (`-m68020 -fbaserel -fomit-frame-pointer -noixemul`), and
`SCOPTIONS` shows the SAS/C settings used for the example programs. Modern m68k-amigaos
GCC (Bebbo) and vbcc both work; with vbcc you'll want `__reg` parameter declarations,
which the `boardinfo.h` macro block does not currently cover — add a `__VBCC__` branch
or hand-write the prototypes.

The `.rev`/`BumpRev`/`AmigaDate` files in the original archive are a simple version
stamping scheme: `<Name>_rev.rev` holds a revision number, `BumpRev` regenerates a
`_rev.i` with `VERSION`, `REVISION`, `VSTRING`, `VERSTAG` macros used by the RomTag and
the `$VER:` string.

## Testing without hardware

Nothing here needs a physical board to be *reviewed*, and quite a lot can be checked
before you ever flash an FPGA or plug in a Zorro card:

- Assemble/compile and check the library structure — RomTag, function table length,
  vector offsets landing at −0x1e and −0x24.
- Verify against the headers that every function pointer you install matches the
  declared register signature.
- Grep your own source for globals and statics.
- Under emulation (WinUAE/Amiberry/vAmiga), the `uaegfx` board type exists and the P96
  stack itself can be exercised, which is useful for testing surrounding tooling even
  though it won't test your hardware path.
- On real hardware, the Tool Types are your bisection tools: `NOBLITTER` isolates
  acceleration bugs, `IGNOREMASK` isolates mask handling, `GRANTDIRECTACCESS` isolates
  aperture handling, `QUIET` for noisy drivers.
