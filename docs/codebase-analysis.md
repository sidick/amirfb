# Codebase analysis

*Snapshot taken 2026-07-26, at commit `e1b9802` ("Support additional
resolutions (issue #29)"). This is a descriptive analysis of what exists and
how it fits together, plus observations — the design authority remains
[proposal.md](proposal.md) and the roadmap remains
[implementation-plan.md](implementation-plan.md).*

## What this is

AmiRFB is a Picasso96 **card driver** (`amirfb.card`) for classic AmigaOS
that has no display hardware at all: the "monitor" is any VNC client. The
driver renders into a fast-RAM shadow framebuffer via P96's own `*Default`
CPU renderers, watches what changes, and serves it over RFB (RFC 6143) via
bsdsocket.library. Input events (pointer, keyboard) come back down the same
TCP connection and are injected through `input.device`. Target floor:
68020, OS 3.0, free Picasso96 (rtg.library 40.x); ~4 MB fast RAM.

Total first-party code is compact: roughly 4,000 lines of C across driver,
server, and portable core, plus ~1,250 lines of host tests.

## Architecture in one paragraph

Two execution contexts, one ring buffer between them. **Card hooks**
(`src/card/amirfb_card.c`) run in whatever task is rendering — often under
layer/Intuition locks, sometimes at interrupt time — so they never touch
the network: each hooked render vector calls the P96 `*Default` renderer to
actually draw, then pushes a compact `dirty_rec` into a lock-free
single-writer/single-reader ring (`src/rfb/dirty_queue.c`) and signals. The
**server process** (`src/amiga/rfb_server.c`, spawned from `InitCard` via
`CreateNewProcTags`) owns all of bsdsocket, drains the queue, and encodes
updates. Changes no hook can see (direct CPU writes under `p96LockBitMap` —
confirmed live to be genuinely unobservable, not a missing hook) are caught
by periodically re-hashing the framebuffer in 32×32 tiles
(`src/rfb/tile_hash.c`), paced by the server's `WaitSelect()` timeout.

## Module map

| Path | Role | Compiles on |
|---|---|---|
| `src/rfb/` | Portable RFB core: session state machine, encoders, pixel-format conversion, dirty queue, tile hashing, DES for VNC Authentication | host **and** m68k |
| `src/card/` | `amirfb.card` AUTOINIT library: ROMTag boilerplate, `FindCard`/`InitCard`, all BoardInfo vectors, render-hook dirty tracking, `-nostdlib` libc shims | m68k only |
| `src/amiga/` | The RFB server process: bsdsocket loop, update sending, input injection | m68k only |
| `include/p96sdk/` | Official P96 card SDK headers, vendored verbatim (CC-BY 4.0, see NOTICE) | — |
| `tests/host/` | Six unit-test binaries + a Python loopback interop test against a real socket | host |
| `tests/copperline/` | Optional Copperline integration harness (skips cleanly if unconfigured; supersedes the old amiberry-based one) | host |
| `tests/emulator/` | Guest scripts shared by amiberry (interactive dev) and Copperline (`tests/copperline/`) testing | — |
| `docs/` | Proposal (design authority), implementation plan, live-verified findings docs, BoardInfo ABI / RTG gotchas references, Avnc prior-art notes | — |

### The portable core (`src/rfb/`)

- **`rfb_session.c`** — transport-agnostic protocol state machine. Never
  touches sockets: bytes in via `rfb_session_input()`, bytes out via a
  caller-supplied write callback, so the identical code runs under
  bsdsocket on the Amiga and plain BSD sockets in host tests. Negotiates
  3.3/3.7/3.8; offers VNC Authentication instead of None when a password
  is configured. A 64-byte input buffer plus need/skip counters handles
  partial and coalesced messages, including discarding arbitrarily large
  `ClientCutText` payloads.
- **`rfb_encode.c`** — Raw, CopyRect, solid-RRE (FillRect synthesis),
  Cursor pseudo-encoding, and Hextile. All pure functions over
  (framebuffer, stride); wire output always goes through explicit
  big-endian put helpers, never struct casts — this catches both
  endianness and alignment issues and is a project style rule.
- **`rfb_pixfmt.c`** — client-format conversion. Real clients (TigerVNC)
  routinely negotiate 32bpp instead of accepting the server's R5G6B5;
  found live as image corruption before this existed.
- **`dirty_queue.c`** — the ring buffer. Power-of-two capacity, unmasked
  monotonic head/tail (count is plain unsigned subtraction), each index a
  single `uint32_t` so an m68k `MOVE.L` is atomic without `Forbid()`. The
  producer never blocks: past a ¾-capacity threshold it coalesces into
  the newest record (degrading it to `DIRTY_OP_GENERIC`, always a safe
  superset), and if the coalesced rect grows to cover most of the screen
  it sets a full-screen-dirty flag instead. The header documents a real
  bug its own tests caught: once coalescing starts, tail stops advancing,
  so a naive "queue full" check can never fire — hence the area-based
  degrade trigger.
- **`tile_hash.c`** — per-tile hashing with a changed-tile
  callback; detection logic only, policy lives in the caller.
- **`rfb_des.c`** — DES solely for VNC Authentication's
  challenge/response (with RFB's famous bit-reversed key convention).

### The driver (`src/card/amirfb_card.c`)

A by-the-book minimal P96 card driver, per the iComp driver-development
guidance: `FindCard` allocates a 2 MB `MEMF_FAST` arena as "VRAM" (sized
larger than one framebuffer after live testing showed P96's allocator
silently falling back to system RAM when `MemorySize` had zero slack);
`InitCard` fills capability fields, installs **every** driver-owned vector
(real logic where correctness demands it — `CalculateBytesPerRow`,
`ResolvePixelClock` — documented safe no-op stubs elsewhere, never NULL),
registers three R5G6B5 modes (800×600, 640×480, 1024×768) by building
`LibResolution`/`ModeInfo` nodes onto `bi->ResolutionsList` itself, and
spawns the server process with `NP_WindowPtr = -1` (a hard-won lesson:
inheriting the boot-time parent's window context caused a live Intuition
lockup symptom).

Six render vectors are hooked for dirty tracking: `FillRect` → synthesised
RRE, `BlitRect` → synthesised CopyRect, and
`InvertRect`/`BlitTemplate`/`BlitPattern`/`DrawLine` → `DIRTY_OP_GENERIC`
(re-encode that rect from the shadow buffer). Each calls the `*Default`
renderer first, so drawing is always correct even if tracking misses.
`DrawLine` uses a deliberately generous bounding square rather than
replicating Bresenham stepping — a documented safety-over-tightness trade.

A notable piece of empirical engineering: **active-mode geometry is derived
from render-op stride, not from `SetGC`.** Live testing showed `SetGC` is
never called by this rtg.library build, and `CalculateBytesPerRow`'s
`ModeInfo*` is sometimes garbage (it once poisoned the active size to tens
of thousands of pixels). The fix (`amirfb_capture_active_geometry`) reads
`RenderInfo->BytesPerRow` — carried by every real render op — and maps
width back to a registered mode. Cross-checking against the iComp wiki's
version table explains the garbage: the `mi` parameter to
`CalculateBytesPerRow` was only *added* in P96 3.3.1, so under the free
2.x-era baseline `a1` simply never carried a meaningful `ModeInfo` — the
observed behaviour is exactly what the version drift predicts. The `mi`
read is now version-gated on rtg.library's `lib_Version` (captured in
`InitCard`; the free baseline reports 40.x, the iComp line 41+), with the
range check retained inside the gate as defence-in-depth for the
pre-3.3.1 iComp window whose exact version/revision threshold is still
unverified (issue #20).

### The server (`src/amiga/rfb_server.c`)

One process, one client at a time. The main loop is a single
`WaitSelect()` blocking on: client socket readable, the dirty-queue Exec
signal, or a timeout that paces the tile-hash scan: 500 ms, or 100 ms while
no other task at the server's priority or above is ready to run. Update policy:
the first request per connection, any non-incremental request and any
palette change get a full frame; other requests are held pending until
there is something the client doesn't have. The server keeps one hash per
32×32 tile of what the client was last sent. A drained `dirty_rec` says
which tiles to check against it, and a chunk of the whole-screen scan runs
after each batch to find changes no hook saw. Changed tiles are merged
into horizontal spans and sent as solid RRE, Hextile or Raw from the
shadow buffer (output is batched per `send()` because bsdsocket per-call
overhead is severe). Blits go out as CopyRect with no pixel reads, and
their destination is checked once the queue is quiet, because either end
may have been drawn on since. `TCP_NODELAY` is set per connection.

Input injection is the most intricate part: pointer events are converted
to relative `IECLASS_RAWMOUSE` deltas against `IntuitionBase->MouseX/Y`
re-read each event (no dead-reckoning drift), since `IND_WRITEEVENT`
accepts no absolute-position event class. Keyboard uses a two-layer
scheme: keymap-independent non-printables via a fixed keysym→rawkey
table, printables inverted through the *active* Amiga keymap via
`MapANSI()` — with refcounted qualifier holds, real down/up semantics,
auto-repeat pass-through, and every injected event carrying the current
qualifier mask (leaving it zero was a live-caught bug: Shift+e typed
lowercase). A fixed 16×16 arrow via the Cursor pseudo-encoding stands in
for the real Intuition pointer image, which is currently unobservable
(issues #28/#30/#31).

## Build and test

- `make test` — any C99 compiler; six unit-test binaries (protocol,
  session, dirty queue, tile hash, DES, Hextile) plus
  `loopback_test.py` driving a real server binary over a socket.
- `make card` / `make card-docker` — m68k cross-build (bebbo amiga-gcc
  locally, or the pinned Docker image). The card links `-nostdlib
  -nostartfiles` — it is an Exec library, not a program — so
  `SysBase`/`DOSBase`/`SocketBase` etc. are defined manually at file
  scope (the proto headers only extern-declare them) and
  `libc_compat.c` supplies `memcpy`/`memset`.
- `make test-lha` — reproducible tester distribution (card + auto-boot
  ScreenMode prefs + plain-English README) via Docker.
- `$VER:` string generation bakes the short git hash into every
  non-release build.
- Guest-side debugging is `KPrintF()` to serial, surfaced on the host via
  amiberry's serial-to-TCP.

Test discipline is good: the portable core has real coverage, and the
dirty queue's tests caught a genuine liveness bug (the frozen-tail
coalescing behaviour) before it ever ran on m68k.

## Project state (issues #1–#35, 2026-07-26)

- **Phase 1 (visible Workbench over VNC): complete.** Verified live under
  free P96 — board accepted, modes registered and openable, real rendered
  content served byte-exact over a live RFB connection.
- **Phase 2 (acceleration mapping + input): complete.** Dirty queue,
  FillRect→RRE / blit→CopyRect synthesis, pointer and keyboard injection
  all closed and live-verified.
- **Phase 3 (completeness): in progress.** Done: Hextile encoder (#9),
  tile-hash scanning (#10), VNC Authentication (#14), Cursor
  pseudo-encoding (#15), multiple resolutions (#29). Open: ZRLE (#17),
  8-bit CLUT (#11), DesktopSize on mode change (#13), mode list from
  MAXMEM/MAXDEPTH ToolTypes (#12), tuning profiles (#16), real pointer
  image (#30/#31).
- **Phase 4 (hardening + release): not started** (#18, #19, #21–#24).

## Observations

Things a reader (or the next work session) should know. None are
disputes with settled design decisions. Each actionable item below is now
tracked: 1 → #36, 2 → #37, 3 → #38, 4 → #39, 5 → #40, 6 → #41, 7 →
comment on #34 (plus the P96 version-drift facts as a comment on #20).

1. **The Hextile encoder is not wired into the server.**
   `rfb_encode_hextile()` is complete and host-tested
   (`tests/host/test_hextile.c`), but nothing outside the tests calls
   it — `amirfb_send_shadow_rect()` still Raw-encodes every
   GENERIC/full-frame rect. Issue #9 (closed) delivered the encoder;
   the server-side switch (respecting the client's SetEncodings
   preference, which `on_encodings` already parses for Cursor) is the
   missing half. Until then, tile-hash-detected changes are paying full
   Raw bandwidth.
2. **Client-advertised encodings are only consulted for Cursor.** The
   session records the full SetEncodings list, but the server sends
   CopyRect and RRE unconditionally. RFC 6143 requires clients to
   support Raw only; a client that omitted RRE/CopyRect from its list
   would technically be within its rights to reject them. Every
   mainstream client accepts both, so this is theoretical — but worth a
   check when the Hextile switch lands, since that code path must
   consult the list anyway.
3. **Width is the sole key for active-mode detection.** The
   stride-derived geometry capture assumes every registered mode has a
   distinct width (true for the current three). Adding, say, 800×480
   alongside 800×600 would silently break height detection. The
   constraint is documented at `g_modes`, but it is enforced only by
   comment; a startup assertion (or deriving height from a
   height-carrying signal when one exists) would harden it.
4. **Register-preservation contract on the mask/mode stubs.** Per the
   iComp driver documentation, `SetMemoryMode`/`SetWriteMask`/
   `SetClearMask`/`SetReadPlane` are called from hot render paths and
   must preserve *all* CPU registers. As empty C stubs compiled at
   `-O2` they compile to bare `rts`, which is safe — but this is
   incidental, not guaranteed by the toolchain. If any of these ever
   gains a body, it needs an asm wrapper (or verified clobber-free
   codegen). Worth a one-line warning comment at the stubs.
5. **Single global connection state.** One client at a time is a settled
   scope decision, and the per-connection reset of the dirty queue,
   button baseline, and held-key/qualifier state is handled. One
   residue: a client that disconnects while holding keys or qualifiers
   leaves them *pressed* on the Amiga side — the reset clears our
   bookkeeping at the *next* connect, but never injects the releases.
   A disconnect-time "release everything held" sweep in
   `serve_connection`'s exit path would fix it cheaply.
6. **Security posture is deliberate and documented.** VNC Authentication
   caps at DES-56 by protocol design; the challenge generator is a
   seeded LCG, explicitly justified as replay prevention rather than
   cryptographic randomness. Password arrives via icon ToolType. All
   fine for the LAN/emulator use case; the proposal's stance (no
   encryption, tunnel if you need it) holds. The one improvement worth
   considering before Phase 4 packaging: rate-limiting failed auth
   attempts, since the server otherwise loops accept() forever.
7. **Server shutdown is unhandled by design-so-far.** The accept loop is
   infinite; `LibExpunge` frees the library but nothing stops the server
   process or frees the `FindCard` arena. In practice a .card library
   loaded by rtg.library is never expunged on a running system, so this
   is dormant — but if expunge ever became reachable (e.g. failed
   `InitCard` after a successful `FindCard`), the process would be
   running code from a freed seglist. Issue #34's allocation-failure
   work is the natural place to define teardown ordering.
8. **Documentation density is a genuine asset.** The code carries its
   empirical findings inline — what was verified live, what was ruled
   out and how, which bugs were caught by which test — and
   `docs/p1.2-mode-registration-findings.md` / `p1.4-workbench-on-board.md`
   record negative results. This is the difference between "comments say
   what the code does" and "comments say what is *known*", and it makes
   the codebase unusually resumable. Worth preserving as a convention.

## Prior art and siblings

- **Avnc (1999–2001)** proved the architecture (P96 virtual card + VNC);
  study notes are tracked as issue #25 with material under `docs/avnc/`.
  AmiRFB deliberately differs in using tile-hashing rather than
  MMU-based dirty detection.
- **`docs/reference-*.md`** are internal notes on the BoardInfo ABI —
  the source of most loader-path and ABI-gotcha knowledge, treated as
  hypotheses to verify live rather than gospel.
- **amiberry's uaegfx driver** (`src/osdep/picasso96.cpp`) served as the
  working reference for mode registration and DisplayID spacing — both
  resolved live bugs here.
