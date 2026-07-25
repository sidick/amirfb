# Emulator integration tests (amiberry)

Local-only harness for P1.4 (issue #4) — `run_emulator_test.py`, run via
`make test-emulator`.

**amiberry only.** Copperline has no network support yet, and this driver is
nothing but networking. amiberry's bsdsocket.library emulation maps guest
sockets onto host sockets, so the guest-side RFB listener is reachable from
the host with no network configuration — confirmed live, repeatedly, during
P1.2-P1.4 work (RFB port 5900 and a serial-to-TCP debug port were both
reached directly from the host).

**Why local-only, not CI:** an OS/Kickstart HDF can't be committed to this
repo for licensing reasons, and neither can either P96 test config (free
2.1b or Simon's licensed iComp 3.x) — there is no committable base image to
build a hosted-CI harness from. `run_emulator_test.py` instead points at a
developer-local `.uae` config via an environment variable and skips cleanly
(exit 0) if it isn't set, so `make test-emulator` is safe to run without a
local setup and never blocks default `make test`/CI.

## Running it

```
AMIRFB_TEST_CONFIG=/path/to/amirfb_p96_free.uae make test-emulator
```

`AMIRFB_TEST_CONFIG` is the absolute path to a local `.uae` config (e.g.
`~/Documents/Amiberry/Configurations/amirfb_p96_free.uae`) with `amirfb.card`
already installed in the guest's `LIBS:Picasso96/` and the guest set to boot
straight to Workbench. `AMIRFB_AMIBERRY_BIN` overrides the amiberry binary
path if it isn't at the default macOS location.

The script launches amiberry headless-ish (`-G`, skipping the config-picker
GUI), waits for the RFB port to become reachable, then drives it with a
real RFB client: handshake assertions (protocol version, security type,
`ServerInit` geometry/pixel format), a full-frame `FramebufferUpdateRequest`,
and a sanity check that the returned framebuffer isn't blank/all-zero —
proof the driver rendered real content, not a strict golden-image diff
(which would need a reference screenshot tied to one specific local VM
state, which we don't have a portable way to store here).

**One-time host setup gotcha (macOS):** if amiberry crashed previously
(e.g. mid-development), the next headless launch can hang on macOS's own
"reopen windows?" crash-recovery modal rather than anything in this repo —
see the `CLAUDE.md` note on `ApplePersistenceIgnoreState`.

Interactive development still uses the amiberry MCP tooling available in
Claude sessions (launch_amiberry / IPC / runtime_screenshot / log tailing)
rather than this script.
