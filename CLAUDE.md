# AmiRFB — project conventions

A Picasso96 **card driver** (`amirfb.card`) that exposes the display as an
RFB (VNC) server over bsdsocket.library, plus input injection — a complete
remote desktop for headless Amigas, real and emulated.

Read first: `docs/proposal.md` (design authority — its decisions are settled,
don't relitigate) and `docs/implementation-plan.md` (phases, reused assets).

## Load-bearing facts

- We are on the **driver side** of the BoardInfo ABI, under a stock free
  Picasso96 (rtg.library v40.x baseline). iComp-P96-only features gate at
  runtime. `docs/reference-*.md` are internal notes on loader-path
  behaviour, probe tooling, and RTG gotchas — treat their claims as
  hypotheses to verify live, not gospel.
- Headers in `include/p96sdk/` are the **official P96 card SDK** (CC-BY 4.0,
  see NOTICE) — verbatim, never edit them. Include with `-Iinclude/p96sdk`
  (they use `<boardinfo.h>`, `<settings.h>`, `<libraries/Picasso96.h>`).
- `~/Downloads/P96CardDevelop.lha` is the **official iComp
  card-developer SDK archive** (CC-BY 4.0, same license as `include/p96sdk/`
  — our vendored `boardinfo.h` is byte-identical to the copy inside it).
  Beyond the headers, it contains a **real, complete, shipped reference
  driver** (`HardWare/PiccoloSD64.card.asm` + `HardWare/CirrusGD5434.chip.asm`)
  — more authoritative than any reverse-engineered third-party source
  (ZZ9000/VA2000/Emu68) for settling driver-contract questions. Confirmed
  live (issue #28): searching that real driver's entire source for
  `ResolutionsList`/`AttachSettings`/`Picasso96Settings` turns up zero hits
  — a card driver's only board-identity job is setting its `BoardType`;
  resolution/mode management is exclusively `Devs:Picasso96Settings` +
  `AttachSettings`/`P96Mode`'s territory, never the driver's. Reach for
  this archive (extract with `lha xq`) before trusting a reverse-engineered
  third-party driver's behaviour as gospel.
- **Never compile m68k code with -malign-int** — BoardInfo needs default
  2-byte alignment. Target is `-mcpu=68020 -noixemul` (P96 floor: 68020,
  OS 3.0).
- `src/rfb/` is portable C99: compiles on host and m68k, explicit big-endian
  wire helpers, no OS includes. `src/card/` and `src/amiga/` are m68k-only —
  host clang/LSP diagnostics about missing `<exec/...>` headers there are
  expected noise.
- In card entry points called through the BoardInfo function table, a6 is
  NOT a library base; all per-board state hangs off `bi->CardData`. **This
  driver deliberately doesn't follow that for its own shared state**
  (`g_amirfb_password`/`g_amirfb_active_geometry`/`g_framebuffer`/
  `g_dirty_queue`/`g_tile_hashes` are plain globals) — see the comment at
  `g_amirfb_password`'s declaration in `src/card/amirfb_card.c` (issue
  #52): the spawned RFB server process has no `BoardInfo*` to reach
  `CardData` with, and the real state (~3.7KB) doesn't fit in
  `CardData`'s 64-byte `ULONG[16]` budget regardless.
- **Card hooks never touch the network.** They run in the rendering task's
  context (sometimes interrupt time, often under layer/Intuition locks):
  enqueue an op record into the interrupt-safe single-writer ring buffer
  (no Forbid), signal, return. All bsdsocket/encoding work lives in the
  server process the driver spawns via CreateNewProc (pri 0/−1); the
  producer never blocks — coalesce under pressure, degrade to a
  full-screen-dirty flag. See proposal §Architecture/Execution model.
- Prior art: Avnc (1999–2001) proved this architecture; study it before
  card work (issue #25). We differ: tile-hashing instead of mandatory MMU.
- **Scripted regression testing: Copperline 0.15+** (`make test-target`,
  `tests/copperline/`), via its `--hostsocket-net host` support (confirmed
  live against the sibling `amipilot` project's own
  `tests/copperline/tcp-host-test.py`, github.com/sidick/amipilot issue
  #55) — the guest's bsdsocket.library delegates straight to a real host
  OS socket, so the guest RFB listener is reachable from the host with no
  bridge/NAT/root setup, same as amiberry's own bsdsocket-emulation
  mapping used to provide. Before 0.15, Copperline had no network support
  at all and this driver (all networking) couldn't use it — that's why
  the old harness (`tests/emulator/`, now superseded by
  `tests/copperline/`) was amiberry-only.
  **Interactive dev is still amiberry** — the amiberry MCP tools
  (launch/IPC/screenshots/log tailing) have no Copperline equivalent in
  this project.
- **Guest hard drives are directory-backed and readable/writable directly
  from the host** — check the `.uae` config's `uaehf0=dir,rw,...` line for
  the host path (e.g. `/Users/simond/Documents/Amiberry/HardDrives/<name>`).
  Prefer `cp`/`diff`/`ls` there over typing guest Shell commands for file
  ops; only reboot (`reset_emulation`) when a library actually needs
  reloading, since AmigaOS libraries load once and don't notice the file
  changing under them.
- **AUTOINIT libraries built with `-nostdlib` get nothing for free.**
  `<proto/exec.h>`/`<proto/dos.h>`/`<proto/bsdsocket.h>` only
  *extern-declare* `SysBase`/`DOSBase`/`SocketBase` (they expect
  ixemul/libnix's normal startup to define and set them) — with no such
  runtime, WE must provide the actual global definitions ourselves, and
  they must be file-scope (a same-named local variable silently shadows
  the global the library's inline call macros actually read, producing a
  link-time "undefined reference", not a compile error). Likewise no
  `memcpy`/`memset` — see `src/card/libc_compat.c`.
- **A spawned background process needs `NP_WindowPtr=(ULONG)-1`.**
  `CreateNewProcTags`'s `NP_WindowPtr`/`NP_ConsoleTask` default to "same as
  parent" — and the parent is whatever boot-time context called
  `InitCard`, not a real caller. Leaving this at default can associate the
  spawned process with things it shouldn't be tied to.
- **"Intuition attempting to reset the Workbench screen, please close:
  AmigaDOS, Software Failure" is benign, not a driver bug** — Workbench
  updating its screen mode with a pending lock, unrelated to our
  networking. Confirmed live: the RFB server keeps working correctly
  (accepts connections, serves full frames) while this dialog is showing.
- **Guest-side debug output: use `debug.lib`'s `KPrintF()`** (link with
  `-ldebug`, `#include <clib/debug_protos.h>`), not a hand-rolled
  serial.device wrapper — it's the standard NDK mechanism and writes to
  the serial port at 9600 baud for free. Host side: the amiberry config
  (`amirfb_p96_free.uae`, not in this repo) has `serial_port=TCP://0.0.0.0:1234`
  permanently set (the amiberry GUI writes this same explicit
  `TCP://0.0.0.0:1234` form when you configure serial-to-TCP through its
  settings panel; the bare `TCP://` we set by hand is equivalent —
  empty host/port just defaults to `0.0.0.0:1234`). **The bind family
  varies between launches**: observed live as IPv6-loopback-only
  `[::1]:1234` (with `127.0.0.1` connection-refused) on one occasion
  and as IPv4 `*:1234` (with `[::1]` never connecting) on another
  (2026-07-26) — try `127.0.0.1` first, fall back to `::1`, or check
  with `lsof -nP -iTCP:1234`. Verified live end-to-end with
  `tools/probe/serialtest.c`. See also the `amiberry-live-testing`
  skill (`.claude/skills/`) for the full live-test workflow. The `/wait`
  suffix (the GUI's "wait for connection" option, producing
  `TCP://0.0.0.0:1234/wait`) has worked for Simon before and is fine to
  use — the SIGABRT seen once was from switching to it on an already-
  running instance, not from `/wait` itself (see the quit/relaunch
  caveat below).
- **If amiberry hangs on launch after a prior crash/kill**, it's likely
  stuck in macOS's own "app quit unexpectedly, reopen windows?" modal
  (invisible in the log — `sample <pid>` shows
  `NSPersistentUIRestorer promptToIgnorePersistentStateWithCrashHistory`),
  not a shared-memory or config issue. Fixed once, permanently, via
  `defaults write com.blitterstudio.Amiberry ApplePersistenceIgnoreState -bool YES`.

## Build / test

- `make test` — host unit tests (any cc; run these for every change to src/rfb).
- `make card` — m68k compile-check (needs m68k-amigaos-gcc on PATH).
- `make card-docker` — same via `tools/amigacc` (Docker, no local toolchain).
- Amiga shell stack is ~4KB: keep large objects off the stack in m68k code.

## Style

- C99, no C stdio in driver/server code on the Amiga side (dos/exec calls).
- Wire-format code never casts structs onto buffers; always the rfb_put/get
  helpers (catches endianness *and* alignment issues).
