# AmiRFB implementation plan

**Basis:** `docs/proposal.md` (P96 Network Display Driver proposal, 2026-07).
**This document:** how we actually build it in this repo, with the concrete
assets, toolchain, and test infrastructure inherited from sibling projects.

## 1. What we are building, and where it sits

A Picasso96 **card driver** (`amirfb.card`) plus support pieces. AmiRFB sits
on the **driver side** of the BoardInfo ABI, underneath a stock Picasso96
installation (free 2.1b-era release as baseline).

**Prior art (proposal update, 2026-07):** Denis Spach's **Avnc** (beta,
1999–2001) proved this exact architecture on period hardware — a VNC server
fed by a special P96 card driver reporting changed rectangles, with an
MMU-based second stage for direct writes. It froze as a beta and its
mandatory MMU tracking excluded 020/030 machines and emulators; we differ by
making tile-hashing the portable answer (MMU optional later), a 68020 floor,
and the emulated audience first. **Avnc's driver and documentation are
required reading before Phase 1 card work** — it likely answers the
free-P96 card-init questions that are our biggest Phase 1 risk (tracked as
task P1.0).

Deliverables (from the proposal, unchanged in scope):

1. `amirfb.card` — virtual board: shadow framebuffer in fast RAM, dirty-op
   capture via the accelerated entry points.
2. RFB server task — RFC 6143 (RFB 3.8, 3.3/3.7 fallback) over
   bsdsocket.library; encodings Raw, CopyRect, RRE, Hextile, ZRLE(emulated
   profile); pseudo-encodings Cursor, DesktopSize, LastRect.
3. Input injection — RFB KeyEvent/PointerEvent → input.device, with the
   three-layer keyboard scheme (MapANSI inversion + fixed non-printable
   table + user remap with key/sequence/action targets).
4. Monitor driver + icon (ToolTypes: MAXMEM, MAXDEPTH, profile), prefs
   editor (Phase 4), Docker/noVNC reference image, Aminet packaging.

## 2. Assets reused from sibling repos

| Asset | Source | Use |
|---|---|---|
| `include/p96sdk/` (boardinfo.h/.i, settings.h/.i, libraries/Picasso96.h/.i, chip proto/clib/inline headers, macros.i, lvo_p96.i) | **Official P96 card dev SDK** (P96CardDevelop + P96Develop 3.6.0, CC-BY 4.0), extracted from `~/Downloads/P96CardDevelop.lha` | Our ABI contract — verbatim official headers, GCC-compatible as shipped. |
| `docs/reference-boardinfo-abi.md`, `docs/reference-rtg-gotchas.md` | Internal | Internal reference notes — read before touching card init. |
| `tools/amigacc` | Docker cross-compile wrapper (`stefanreinauer/amiga-gcc`, bebbo GCC 6.5) | Copied. |
| `PiccoloSD64.card.asm` + card SDK headers | `~/Downloads/P96CardDevelop.lha` | Reference card driver — the canonical answer for entry-point semantics. Referenced, not copied. |
| FindCard/InitCard call order | Internal research notes | How a P96 engine loads a card — our init sequence must satisfy it. |
| Makefile shape: host `CC` + `M68K_CC`, Docker targets, lha packaging | amiauth | Replicated here. |
| `src/core` (portable) vs `src/amiga` (OS-only) split | amiauth | Here: `src/rfb` (portable, host-tested) vs `src/card` + `src/amiga`. |
| ENV:/ENVARC: prefs pattern (`GetVar`/`SetVar`) | `~/src/amiauth/src/amiga/prefs.c` | For prefs editor + MAXMEM env mirror (Phase 3/4). |
| bsdsocket usage pattern | `~/src/amiauth/src/amiga/sntp.c` | Library-open discipline, hostname handling. |
| `tools/mkicons.py`, `tools/docs2guide.py` | amiauth | Icons + AmigaGuide at packaging time (Phase 4). |
| Golden-test discipline (scripted input, byte-exact expected output, deterministic runs) | os-replacement-wip `tools/golden.py`/`rig.py` | Methodology only — the rig itself is Copperline-based and unusable here (see below). |
| VERTAG version-string convention | os-replacement-wip `src/c/common/vertag.h` | Adopted for all shipped binaries. |
| Stack/gotcha notes (`spec/dos-library-gotchas.md`) | os-replacement-wip | Background reading; 4KB shell stack discipline applies to our CLI tools. |

## 3. Toolchain and build

- **Cross-compiler:** bebbo amiga-gcc via Docker (`tools/amigacc`), same image
  as both sibling repos. Target `-mcpu=68020 -noixemul`. **Never**
  `-malign-int` — it breaks BoardInfo layout (2-byte m68k alignment is
  load-bearing; see reference-rtg-gotchas.md).
- **Host compiler:** any C99 `cc` for the portable RFB core and unit tests.
  Everything in `src/rfb/` compiles on host and m68k; fixed-width types come
  from `src/rfb/rfb_types.h`, big-endian wire helpers are explicit (the m68k
  is big-endian; the host usually isn't — tests catch byte-order bugs).
- `make test` — host unit tests, no emulator, no Docker.
- `make card` — m68k objects via local `m68k-amigaos-gcc` if on PATH.
- `make card-docker` — same via `tools/amigacc` (no local toolchain needed).

## 4. Test strategy

**Scripted regression: Copperline 0.15+.** Before 0.15, Copperline had no
network support at all, and this project is nothing *but* networking, so
the os-replacement-wip Copperline rig didn't transfer and the harness below
was amiberry-only. 0.15 added `--hostsocket-net host` (confirmed live
against the sibling `amipilot` project's own Copperline harness,
github.com/sidick/amipilot issue #55): the guest's bsdsocket.library
delegates straight to a real host OS socket, so a guest RFB listener is
reachable from the host with zero network setup — the same property
amiberry's own bsdsocket.library emulation (guest sockets map to host
sockets) provided, but from a deterministic, scriptable emulator instead.
**Interactive development still uses amiberry** (the amiberry MCP tooling
available in Claude sessions — launch, IPC, screenshots, memory inspection,
log tailing) — Copperline has no equivalent interactive tooling in this
project; it's used for the scripted regression harness only.

Layers, cheapest first:

1. **Host unit tests** (`tests/host/`): RFB message serialisation, pixel
   format negotiation/conversion, encoders (Raw/RRE/Hextile/CopyRect
   synthesis), dirty-rectangle queue logic, keysym tables. This is where the
   bulk of the protocol correctness lives, and it needs no Amiga at all.
2. **Loopback protocol tests**: run the portable server core on the host
   behind a socket shim, connect with a Python RFB client
   (`vncdotool`/hand-rolled), assert handshake/encoding behaviour against
   RFC 6143. Catches interop issues before m68k enters the picture.
3. **Copperline integration** (`tests/copperline/`, `make test-target`): boot
   an OS 3.x + free-P96 + TCP-stack Workbench install with `amirfb.card`
   installed, connect a host-side RFB client over `--hostsocket-net host`,
   screenshot-compare. Local-only (see `tests/copperline/README.md`'s "Why
   local-only, not CI" — no committable base image, independent of which
   emulator runs it), so CI still doesn't run this layer.
4. **Client matrix** (Phase 4): noVNC, TigerVNC, RealVNC Viewer, macOS Screen
   Sharing; free P96 and iComp P96 as distinct configurations; real hardware
   last.

A useful inversion from the proposal: because the driver *is* an RFB server,
the test API is the product. Once Phase 1 works, every later phase is testable
with the same Python client harness.

## 5. Repository layout

```
amirfb/
├── Makefile
├── CLAUDE.md                  # project conventions for Claude sessions
├── NOTICE                     # CC-BY attribution for P96 SDK-derived headers
├── docs/
│   ├── proposal.md            # the source proposal (design authority)
│   ├── implementation-plan.md # this file
│   ├── reference-boardinfo-abi.md   # internal reference notes
│   └── reference-rtg-gotchas.md     # internal reference notes
├── include/
│   └── p96sdk/                # official P96 SDK headers (CC-BY 4.0, verbatim)
│       ├── boardinfo.h/.i     # BoardInfo ABI + card/chip entry points
│       ├── settings.h/.i
│       ├── libraries/Picasso96.h/.i
│       ├── proto|clib|inline/…# Picasso96_chip call interfaces
│       └── macros.i, lvo_p96.i
├── src/
│   ├── rfb/                   # portable RFB core — compiles host + m68k
│   │   ├── rfb_types.h        # fixed-width types, BE wire helpers
│   │   ├── rfb_proto.h        # RFC 6143 constants + wire structs
│   │   ├── rfb_pixfmt.c/h     # PixelFormat construction / conversion
│   │   └── rfb_encode.c/h     # encoders (Raw now; RRE/Hextile/CopyRect next)
│   ├── card/                  # amirfb.card — m68k only, real (not skeleton)
│   │   ├── amirfb_card.c      # AUTOINIT library + FindCard/InitCard + vectors
│   │   ├── amirfb_card.h      # fixed Phase 1 geometry (800x600 R5G6B5)
│   │   └── libstart.S         # run-guard entry (offset 0)
│   └── amiga/                 # server task, input injection, prefs — m68k only
│       └── (Phase 1+)
├── tests/
│   ├── host/test_rfb.c        # host unit tests
│   └── emulator/
│       ├── README.md          # amiberry harness plan
│       └── guest/*.script     # guest-side AmigaDOS scripts (Execute-able from Source:)
└── tools/
    ├── amigacc                # Docker cross-compile wrapper
    └── patch_tooltype.py      # rewrite one ToolType string in a classic .info icon
```

**P1.2 status (2026-07-25): COMPLETE, verified live end-to-end.** Built as
a real AUTOINIT Exec library (`src/card/amirfb_card.c` + `libstart.S`)
and tested under the dev VM's free P96 (rtg.library 40.3945) using the
decided stock-monitor architecture: a copy of the stock P96 monitor
binary with an icon tooltype-patched to `BOARDTYPE=amirfb` (via
`tools/patch_tooltype.py`). `P96CheckBoards` reports `Board 0:
amirfb.card`, 960,000 bytes (== 800×600×2), RGBFormats `R5G6B5` — the
BoardInfo ABI wiring, struct layout, and library boilerplate are all
correct. The follow-up mystery (`ModeList` initially showed zero modes)
is resolved: a card driver must build its own `struct LibResolution` +
`struct ModeInfo` and add them to `bi->ResolutionsList` itself during
`InitCard` (confirmed against Amiberry's own working uaegfx source,
`~/src/amiberry/src/osdep/picasso96.cpp`) — not automatic from capability
fields, unrelated to `DEVS:Picasso96Settings`. With
`AmirfbRegisterResolution()` added, `ModeList` shows `amirfb.card:
800x600 16 bit HiColor RGB`, and a screen opens successfully via both
plain Intuition and `p96OpenScreenTags`. Full story:
`docs/p1.2-mode-registration-findings.md`, issue #2 (closed).

## 6. Phases → concrete milestones

Estimates from the proposal (total ~200–300h to 1.0).

### Phase 1 — visible Workbench over VNC (40–60h)

Goal: fixed 800×600×16 mode, shadow FB, Raw-encoding server, amiberry-hosted,
one VNC client shows Workbench. No acceleration mapping, no input.

0. **P1.0 Avnc study**: materials fetched from
   http://dspach.free.fr/amiga/avnc/ into `docs/avnc/` (beta6b archive +
   doc; binary-only, no source — clean-room: observable behaviour and docs
   only). Initial findings in `docs/avnc/README.md`; headline: its
   `p96fb.card` is **~6KB**, so the card-init surface period P96 requires
   is small. Remaining: run beta6b under amiberry (040+MMU config) and
   observe its P96 integration live.
1. **P1.1 Portable RFB core**: handshake (3.8 + 3.3/3.7 fallback), security
   None, ServerInit, FramebufferUpdateRequest → full-frame Raw update.
   Host-tested against a Python client on loopback. *(done)*
2. **P1.2 Card skeleton that P96 accepts**: `amirfb.card` exporting
   FindCard/InitCard; fast-RAM arena registered as board memory; one
   registered, openable 800×600 R5G6B5 mode. *(done — verified live: a
   screen opens successfully via both plain Intuition and
   p96OpenScreenTags; see docs/p1.2-mode-registration-findings.md)*
3. **P1.3 Server process on Amiga**: *(done — verified live, 2026-07-25;
   see `src/amiga/rfb_server.c` and below)*. Per the proposal's execution
   model, `InitCard` spawns the server via `CreateNewProcTags` (priority
   0, `NP_WindowPtr=-1` since it's a headless background task — no DOS
   error requesters); the server owns bsdsocket (opened in its own
   process, per the model), listens on port 5900, and pushes a full-frame
   Raw update on any `FramebufferUpdateRequest`. Phase 1 content is
   deliberately simple (no dirty-region queue yet — Phase 2/issue #5
   plugs a real producer into this same process/queue boundary).
   Boot integration uses the **stock P96 monitor binary** (decided — see
   §7): the user's monitor icon carries `BOARDTYPE=amirfb` plus our custom
   tooltypes (MAXMEM, MAXDEPTH, PORT, …), which the stock binary ignores
   and our card reads for itself at InitCard time (monitor process context:
   GetProgramName/GetProgramDir + icon.library; ENV:AmiRFB/ fallback).
   `p96boot.c` remains a reference for understanding the boot sequence, not
   something we ship.

   **Verified live end-to-end**: booted the dev VM, connected a real
   Python RFB client from the host to guest port 5900 over amiberry's
   bsdsocket emulation, and completed the full protocol: RFB 3.8
   handshake → SecurityResult OK → ServerInit (800×600, pixel format
   decodes to exactly R5G6B5) → `FramebufferUpdateRequest` →
   960,000-byte Raw update (== the full arena). The RFB core, the socket
   bridge, and the process-spawn model all work together correctly on
   real (emulated) hardware.

   Two build/runtime bugs found and fixed along the way, worth noting for
   future AUTOINIT-library-with-no-C-runtime work: (1) `-nostdlib` means
   no `memcpy`/`memset` either — added `src/card/libc_compat.c`, linked
   m68k-only; (2) `<proto/dos.h>`/`<proto/bsdsocket.h>` only
   *extern-declare* `DOSBase`/`SocketBase` (expecting ixemul/libnix's
   normal startup to define them) — since we have no such runtime, we
   must provide the actual global definitions ourselves, exactly like
   `SysBase`. A `SocketBase` **local variable** inside `AmirfbServerTask`
   silently shadowed the real global the bsdsocket inline macros read,
   producing a link-time "undefined reference" rather than a compile
   error — moved to file scope.

   One benign, non-blocking behaviour observed and worth documenting so
   it isn't mistaken for a driver bug later: on some boots, Intuition
   shows "attempting to reset the Workbench screen, please close: AmigaDOS,
   Software Failure" — this is Workbench trying to update its screen mode
   with a pending lock, unrelated to our networking code (confirmed live:
   the RFB connection above completed successfully while this dialog was
   still showing, and amiberry's own log shows our `socket`/`bind`/`listen`
   calls succeeding cleanly before and independent of it).
4. **P1.4 amiberry test config**: *(done — issue #4 closed)* local-only
   scripted harness — no committable CI base image (OS/Kickstart HDF, nor
   either P96 test config, can be committed for licensing reasons; see
   open question 6). `tests/emulator/run_emulator_test.py`, wired to
   `make test-emulator`, launches amiberry headless against a
   developer-local `.uae` config (env var, never in git), waits for the
   RFB port, and drives it with a Python client (handshake assertions,
   full-frame update, non-blank-framebuffer sanity check as a soft
   warning, not a hard requirement — a never-provisioned VM (no
   `ENVARC:Sys/ScreenMode.prefs` yet, see below) boots with Workbench on
   the native display and a blank board, which is expected there, not a
   regression). Skips cleanly when the env var isn't set — not runnable
   in hosted CI. Verified live against the real dev VM: full pass, clean
   shutdown.

Exit criterion (as stated in the proposal): `vncviewer amiga-host:5900`
shows a live Workbench. **Achieved with the strongest possible reading**
(2026-07-25): a from-scratch, fully unattended VM boot (clean kill +
relaunch, zero manual steps) shows a live Workbench desktop over VNC —
943,680/960,000 non-zero framebuffer bytes read back over a real RFB
connection, decoding to the actual Workbench desktop. Mechanism: a
correctly-formed `ENVARC:Sys/ScreenMode.prefs` (Saved via the real
`SYS:Prefs/ScreenMode` GUI, not hand-built — checked in as
`tools/screenmode-amirfb-800x600-16bit.prefs`) makes our board
Workbench's default screen mode on every subsequent boot via AmigaOS's
normal `LoadWB` path; `tests/emulator/guest/startup.script` provisions
it once (`IF NOT EXISTS` guard, so a later deliberate choice via the
Prefs GUI isn't clobbered). See docs/p1.4-workbench-on-board.md's "FULL
RESOLUTION" section — an earlier attempt at exactly this crashed and was
wrongly diagnosed as a P96-version feature gate (V3.3.0+); the real
cause was a bug in that attempt's hand-built prefs-file bytes, not any
free-P96 limitation.

Also verified live end-to-end (P1.3/P1.4 above, independent of the above):
a manually-opened test screen on our board, with real graphics
(`p96RectFill` colour bands) rendered by P96 into the board's actual
on-board VRAM, read back byte-exact over RFB. The scripted harness
(`make test-emulator`) gives a repeatable protocol-level regression check
on top of both.

### Phase 2 — acceleration mapping + input (50–75h)

- Dirty-region queue between card hooks and server process. The design is
  now settled by the proposal's execution-model section: hooks push compact
  op records (rect, op type, palette snapshot) into a shared ring buffer
  with single-writer atomic discipline (interrupt-safe, **no Forbid** —
  hooks run in the rendering task's context, sometimes at interrupt time,
  often under layer/Intuition locks), signal the server, return in
  microseconds. Producer never blocks: under pressure coalesce rectangles,
  degrading to a single full-screen-dirty flag. Remaining work is the
  concrete record format and sizes, not the architecture.
- FillRect→RRE, screen-to-screen blit→CopyRect synthesis; other accelerated
  ops enqueue dirty rects encoded from shadow.
- Input: PointerEvent → input.device mouse events; KeyEvent via the
  three-layer scheme (automatic MapANSI layer + fixed non-printable table;
  user remap table format defined but editor deferred).
- Exit: daily-usable remote Workbench (~100h cumulative mark).

### Phase 3 — completeness (40–60h)

Independent chunks: Hextile; tile-hash scanning for LockBitMap'd bitmaps;
8-bit CLUT + palette tracking; full mode list from MAXMEM/MAXDEPTH budget
logic; DesktopSize on mode switch; VNC Authentication; Cursor pseudo-encoding;
the two tuning profiles; ZRLE (emulated profile).

### Phase 4 — hardening + release (70–120h)

Prefs editor with capture mode (30–50h alone, to UI-style-guide standard —
use the amiga-ui-style-guide skill and ReAction patterns from amiauth GUI);
FakeNativeModes headless config; client matrix + iComp P96 gate enumeration;
real-hardware profile tuning; Docker reference image with noVNC; icons
(mkicons.py), AmigaGuide (docs2guide.py), lha packaging, Aminet release.

### Later / companion (out of 1.0 scope)

AHI audio forwarding (Phase 5, 40–60h); Electron/Tauri companion viewer
(50–90h); MMU dirty-page tracking; game controller input (proposal §Game
controller input — layered: host-side pad-to-keyboard mappers work today
with zero driver work; optional GII extension in the server plus a
lowlevel.library ReadJoyPort SetFunction shim for true axes/buttons via
UltraVNC; companion viewer Gamepad API as the transparent path. Matters
most in the headless container deployment, where VNC is the only input
that exists).

## 7. Design decisions already made (from proposal — do not relitigate)

- Free Picasso96 (rtg.library v40.x) is the baseline; iComp features by
  runtime detection only; workarounds for free-release bugs unconditional.
- RFC 6143 / RFB 3.8 with 3.3/3.7 fallback; no RealVNC 4.x/5.x, no ARD
  auth, no KasmVNC. Security: None + VNC Auth; TLS via host-side tunnels.
- Tight encoding deferred; Hextile is the tiled workhorse.
- DesktopSize is mandatory; client resize requests declined.
- Client-side cursor via Cursor pseudo-encoding (no softsprite pushing).
- OS 3.0+, 68020+, 4MB fast min / 8MB rec.; amiberry for all emulator work.
- Shadow FB embraced; LockBitMap handled by scoped tile-hashing, not MMU
  (Avnc's mandatory-MMU approach is exactly what we're avoiding).
- Execution model: card hooks never touch the network. Hooks enqueue op
  records into an interrupt-safe single-writer ring buffer and signal; a
  server process spawned via CreateNewProc at driver init owns bsdsocket,
  encoders and pacing at priority 0/−1; producer never blocks (coalesce,
  degrading to full-screen-dirty). Server is written against the queue
  interface as if external (standalone-daemon option preserved).
- **Stock P96 monitor binary, no custom monitor program** (decided
  2026-07-25, compatibility): the monitor icon carries BOARDTYPE=amirfb
  plus our custom tooltypes, which the stock binary ignores (proven safe —
  Avnc's FBWIDTH/FBHEIGHT precedent) and the .card reads for itself during
  InitCard, with ENV:AmiRFB/ as fallback/mirror. Consequences: (a) P1.2
  must verify InitCard's process context and icon reachability under the
  free rtg.library; (b) we cannot redistribute iComp's monitor binary, so
  install docs/Installer have the user duplicate an existing P96 monitor
  file — exactly Avnc's install pattern.

## 8. Open questions / risks (tracked, not blocking scaffold)

1. Free-P96 card-init undocumented corners (Phase 1 risk) — mitigate by
   probing early with our own tooling, and the Avnc study (P1.0) may answer
   the rest — its driver initialised against exactly this era of P96.
2. iComp-era feature gates to enumerate during Phase 1 with both SDKs.
3. Name: "AmiRFB" is a working title; repo is `amirfb` — fine for now.
4. License for this repo: not yet chosen (Apache-2.0 + CC-BY notice for
   SDK-derived headers is one candidate; the NOTICE here already covers the
   headers). Decide before first public release.
5. ~~amiberry guest-listener specifics: confirm bsdsocket emulation exposes
   a guest listening socket on the host loopback~~ **Resolved**: confirmed
   live, repeatedly — RFB port 5900 and a serial-to-TCP debug port were
   both reached directly from the host with zero guest-side network
   config, via `bsdsocket_emu=true`. That setting is also the answer to
   "which TCP stack" for the test harness: amiberry's own built-in
   bsdsocket emulation, not a real guest-installed stack.
6. P1.4 test-harness base image: no OS/Kickstart HDF (nor either P96 test
   config — free 2.1b or the licensed iComp 3.x) can be committed to the
   repo for licensing reasons, so a CI-runnable harness with a committed
   base image is off the table for now. P1.4 is scoped down to a
   local-only script (developer's own `.uae` config via env var, never in
   git) — see issue #4 and `tests/emulator/README.md`.
