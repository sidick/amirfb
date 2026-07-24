# AmiRFB — project conventions

A Picasso96 **card driver** (`amirfb.card`) that exposes the display as an
RFB (VNC) server over bsdsocket.library, plus input injection — a complete
remote desktop for headless Amigas, real and emulated.

Read first: `docs/proposal.md` (design authority — its decisions are settled,
don't relitigate) and `docs/implementation-plan.md` (phases, reused assets).

## Load-bearing facts

- We are on the **driver side** of the BoardInfo ABI, under a stock free
  Picasso96 (rtg.library v40.x baseline). iComp-P96-only features gate at
  runtime. `~/src/p96-experiment` implements the *engine* side of the same
  ABI and is the best source of loader-path knowledge, probe tools, and
  gotchas (`docs/reference-*.md` here are copies of its docs).
- Headers in `include/p96sdk/` are the **official P96 card SDK** (CC-BY 4.0,
  see NOTICE) — verbatim, never edit them. Include with `-Iinclude/p96sdk`
  (they use `<boardinfo.h>`, `<settings.h>`, `<libraries/Picasso96.h>`).
- **Never compile m68k code with -malign-int** — BoardInfo needs default
  2-byte alignment. Target is `-mcpu=68020 -noixemul` (P96 floor: 68020,
  OS 3.0).
- `src/rfb/` is portable C99: compiles on host and m68k, explicit big-endian
  wire helpers, no OS includes. `src/card/` and `src/amiga/` are m68k-only —
  host clang/LSP diagnostics about missing `<exec/...>` headers there are
  expected noise.
- In card entry points called through the BoardInfo function table, a6 is
  NOT a library base; all per-board state hangs off `bi->CardData`.
- **Emulator testing is amiberry only** — Copperline has no network support,
  and this driver is all networking. amiberry's bsdsocket emulation maps
  guest sockets to host sockets, so the guest RFB listener is reachable from
  the host directly. Interactive dev: the amiberry MCP tools.

## Build / test

- `make test` — host unit tests (any cc; run these for every change to src/rfb).
- `make card` — m68k compile-check (needs m68k-amigaos-gcc on PATH).
- `make card-docker` — same via `tools/amigacc` (Docker, no local toolchain).
- Amiga shell stack is ~4KB: keep large objects off the stack in m68k code.

## Style

- C99, no C stdio in driver/server code on the Amiga side (dos/exec calls).
- Wire-format code never casts structs onto buffers; always the rfb_put/get
  helpers (catches endianness *and* alignment issues).
