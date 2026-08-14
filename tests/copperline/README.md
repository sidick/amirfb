# Emulator integration test (Copperline)

Local-only harness for P1.4 (issue #4) — `run_copperline_test.py`, run via
`make test-target`. Supersedes the amiberry-based harness that used to live
here as `tests/emulator/run_emulator_test.py`.

**Copperline 0.15+, via `--hostsocket-net host`.** Confirmed against the
sibling `amipilot` project (`tests/copperline/tcp-host-test.py`,
github.com/sidick/amipilot issue #55): Copperline's `net = "host"`
hostsocket backend delegates the guest's bsdsocket.library straight to a
real host OS socket for connect/send/recv/bind/listen/accept, so the
guest-side RFB listener is reachable from the host with zero bridge/NAT/
root setup — the same end-to-end reachability property the old amiberry
harness relied on (amiberry's own bsdsocket emulation maps guest sockets
onto host sockets), but from a deterministic, scriptable emulator instead.

Before 0.15 this repo used amiberry exclusively (see `CLAUDE.md`'s git
history / `tests/emulator/README.md`) because Copperline had no network
support at all. **amiberry is still used for interactive development** —
the amiberry MCP tooling (launch, IPC, screenshots, log tailing) — this
harness is specifically for scripted, headless regression checks.

**Why local-only, not CI:** an OS/Kickstart HDF can't be committed to this
repo for licensing reasons, and neither can either P96 test config (free
2.1b or Simon's licensed iComp 3.x) — there is no committable base image to
build a hosted-CI harness from, regardless of which emulator runs it.
`run_copperline_test.py` instead points at a developer-local `.toml` config
via an environment variable and skips cleanly (exit 0) if it isn't set, so
`make test-target` is safe to run without a local setup and never blocks
default `make test`/CI.

## Setup

1. Copy `copperline.example.toml` to `copperline.local.toml` (gitignored —
   holds machine-specific absolute paths).
2. Point it at the **same** Workbench install directory already used for
   amiberry testing — it already has amirfb.card auto-install and
   ScreenMode.prefs provisioning wired up via
   `tests/emulator/guest/startup.script` (installed one-time via
   `tests/emulator/guest/install-hook.script`; see that script's own
   comments). No separate Copperline-side guest provisioning is needed —
   Copperline just needs the same two directories mounted under the volume
   names that hook already expects: `Workbench` (boot volume) and `Source`
   (this repo checkout, so `Source:build/amirfb.card` is reachable).
3. Fill in `rom`: a Kickstart 3.2 ROM image (`A1200.47.115.rom` or
   equivalent).
4. **One-time per guest disk (issue #66): enable the PORT ToolType so the
   guest listens on 5901, not the real 5900.** Copperline's
   `--hostsocket-net host` bridges the guest's RFB listener straight onto
   a REAL host socket, so testing on the standard port can silently
   collide with an already-running real VNC/Screen Sharing server on the
   host (confirmed live: one such collision ate a test guest's own
   bind() attempts entirely, with no useful error on the guest side). The
   monitor icon at `<Workbench>/Devs/Monitors/AmiRFBMon.info` ships with
   `(PORT=5901)` present but inactive (parens = disabled); enable it once:
   ```
   python3 tools/patch_tooltype.py <Workbench>/Devs/Monitors/AmiRFBMon.info "(PORT=5901)" "PORT=5901"
   ```
   Active for every future boot of this guest disk afterward -- both
   `run_copperline_test.py`/`issue54_menu_delay.py` and
   `tools/rfb_client.py`'s own default already assume 5901.

```
AMIRFB_COPPERLINE_CONFIG=/path/to/copperline.local.toml make test-target
```

**Why `run_copperline_test.py` doesn't rely on the guest's own auto-install
hook for freshness (2026-08-11):** narrowed down live to a real Copperline
bug -- a guest `Copy`/`Delete` against a file P96's `rtg.library` has
`LoadSeg`'d as a resident AUTOINIT library during the *same* boot (exactly
what `amirfb.card` is, loaded early during `InitCard`) silently no-ops:
no error, but the host file is left byte-for-byte unchanged, so the guest
session keeps quietly running whatever build was already on disk. A range
of narrower cases -- plain existing-file overwrite on a fresh
`[[filesys]]` mount, the same `Libs/Picasso96/` directory but a file
nothing ever loaded, cross-process host-side replacement, even opening
and fully reading the real 26KB multi-hunk binary earlier in the same
boot -- were all confirmed working correctly; it's specific to a file
still `LoadSeg`-resident when the overwrite is attempted. `tests/
copperline/_common.py`'s `install_card_from_host()` sidesteps this
entirely: it writes `build/amirfb.card` straight onto the `Workbench`
mount's own `Libs/Picasso96/amirfb.card` from the host, before Copperline
(and therefore `rtg.library`) ever starts, so the file is never resident
before the fresh copy lands. `run_copperline_test.py` and `tests/
copperline/issue54_menu_delay.py` both call this automatically -- no
setup needed beyond the two mounts above. The guest's own boot-time
`Copy` hook in `startup.script` still runs too (harmless under
Copperline: since the host already installed the right content before
boot, the hook's own no-op doesn't matter anymore) and remains the only
mechanism for interactive amiberry sessions, which have no equivalent
host-side pre-boot step and (per available evidence) don't share this
Copperline-specific bug.

`AMIRFB_COPPERLINE_BIN` overrides the `copperline` binary if it isn't on
`PATH` (`brew install copperline`).

The script launches Copperline headless (`--cpu 68020 --chip 2M
--accelerator 8M --chipset AGA --noaudio --hostsocket-net host --control
127.0.0.1:0` — `--control` without `--control-gui` is what actually keeps
it window-less; confirmed live, 2026-08-10, no `copperline` process shows
up in the macOS process/window list at all with it set, vs. a real window
without it. The script never drives the JSON-RPC server it opens, just
relies on that side effect. The CPU/accelerator profile is the same one
`amipilot`'s own Copperline checks settled on to keep fast RAM out of
Zorro II autoconfig space; we don't emulate an RTG board here since
amirfb.card *is* the board, registered
directly via BoardInfo rather than through Copperline's own `[rtg]`
hardware emulation), waits for the RFB port to become reachable on the
host, then drives it with a real RFB client: handshake assertions
(protocol version, security type, `ServerInit` geometry/pixel format), a
full-frame `FramebufferUpdateRequest`, and a sanity check that the
returned framebuffer isn't blank/all-zero — proof the driver rendered real
content, not a strict golden-image diff (which would need a reference
screenshot tied to one specific local VM state, which we don't have a
portable way to store here).

Interactive development still uses the amiberry MCP tooling available in
Claude sessions (launch_amiberry / IPC / runtime_screenshot / log tailing)
rather than this script — see the `amiberry-live-testing` skill.
