---
name: amiberry-live-testing
description: Live-test amirfb.card in amiberry — install the card into the guest drive from the host, capture KPrintF serial output (connect BEFORE resetting or boot-time output is lost), verify the RFB server end-to-end, and decode frames for visual checks. Use whenever a change needs verifying in the real emulator rather than host unit tests.
---

# Live-testing amirfb.card in amiberry

Workflow for verifying a driver/server change against the real thing:
free Picasso96 under amiberry, with serial diagnostics and a live RFB
client. Everything here was worked out live; follow the ordering — two
of the steps are order-sensitive in ways that silently lose data.

## 0. Build and install the card (no guest interaction needed)

```
make card-docker          # or `make card` with m68k-amigaos-gcc on PATH
```

The guest's Workbench drive is directory-backed and writable from the
host. Find it in the `.uae` config's `uaehf0=dir,rw,DH0:...` line
(config name: `amirfb_p96_free.uae`, via the amiberry MCP
`get_config_content` tool). The installed card is at
`<DH0>/Libs/Picasso96/amirfb.card` — back it up, then `cp` the fresh
`build/amirfb.card` over it. **The running guest will not notice**:
AmigaOS loads libraries once; the new card only takes effect after a
reboot (step 2).

## 1. Attach the serial capture BEFORE resetting

`KPrintF()` output goes to amiberry's serial-over-TCP port (1234). The
listener exists for the whole emulator lifetime, but **anything printed
while no client is connected is simply gone** — and the interesting
lines (`FindCard`/`InitCard`, mode registration, server startup) are
printed early in boot. So the order is always:

1. Connect the serial client.
2. *Then* `reset_emulation` (hard) to reboot onto the new card.

Never the other way round; a capture attached after boot shows only
future output, and "no serial output" then looks like a driver failure
when it's a harness mistake.

Gotchas:

- **Bind family varies between launches.** The same
  `serial_port=TCP://0.0.0.0:1234` config has produced an
  IPv6-loopback-only listener (`[::1]:1234`, `127.0.0.1` refused) on
  one occasion and an IPv4 `*:1234` listener (`::1` never connects) on
  another. Don't assume: try `127.0.0.1:1234` first, fall back to
  `::1:1234`, or just check with `lsof -nP -iTCP:1234`. After
  connecting, confirm with `lsof ... | grep ESTABLISHED` before
  resetting.
- Run the capture as a background process streaming to a scratchpad
  file (a small Python retry-connect-then-stream loop works well; plain
  `nc` also works once you know the right address family). Stop it
  when done — it holds the one serial connection.
- Don't hot-switch `serial_port` settings on a running instance (adding
  `/wait`, changing ports): quit and relaunch instead. `/wait` itself
  is fine from a fresh launch and guarantees boot output capture, but
  leaves the config blocking future manual launches until something
  connects — revert it afterwards if you set it.

Expected healthy boot output (order matters — version line proves the
runtime P96 gate, listen line proves the server process spawned):

```
amirfb: InitCard entry
amirfb: InitCard: rtg.library version 40
amirfb: AmirfbServerTask: listening on port 5900
```

## 2. Reboot onto the new card

`reset_emulation` with `hard: true` (MCP tool). Soft reset is not
enough to guarantee the card is re-read from disk. `warpboot=true` is
set in the config, so boot completes in seconds; wait for the
`listening on port 5900` serial line rather than sleeping a fixed time.

## 3. Verify over RFB — the host display is NOT the test

amiberry's bsdsocket emulation maps guest sockets onto host sockets, so
the guest's listener is directly reachable at `127.0.0.1:5900`.

**A black emulator window / black `runtime_screenshot_view` is the
expected success state**, not a failure: when Workbench boots onto our
virtual board there is nothing on the host-visible display — the RFB
stream *is* the display. Judge the test by the RFB frame, not the
emulator window. (The screenshot is still useful for spotting boot
failures: if you can see Workbench or a requester on the *host* screen,
the guest is NOT on our board.)

Minimum end-to-end check, as a small Python client against
`127.0.0.1:5900`:

1. Read `RFB 003.008`, send `RFB 003.008\n`.
2. Security: expect type 1 (None) unless a `PASSWORD=` ToolType is
   active on the monitor icon; select it, expect SecurityResult 0.
3. ClientInit (shared=1), parse ServerInit: width/height must match the
   active mode (800×600 default), pixfmt bpp=16 depth=16 big-endian
   truecolour (R5G6B5), name `AmiRFB`.
4. Send a non-incremental FramebufferUpdateRequest for the full screen;
   expect one Raw rect of exactly `w*h*2` bytes (plus a Cursor
   pseudo-rect, encoding −239, if the client advertised it), with
   substantially non-zero content.

For a visual check, decode the Raw frame (big-endian R5G6B5 →
RGB888) to a PPM, `sips -s format png` it, and look at it: correct
geometry and sharp text proves the stride/mode-detection path; smeared
diagonal garbage means a stride mismatch.

## 4. Clean up

- Stop the background serial capture task.
- Restore the backed-up card only if the new one is broken; otherwise
  the installed card should stay in sync with what was just verified.

## Related facts (CLAUDE.md "Load-bearing facts" has the full list)

- The "Intuition attempting to reset the Workbench screen" requester is
  benign and unrelated to the driver; the RFB server keeps working
  while it shows.
- If amiberry hangs on launch after a crash/kill, it's the macOS
  persistence-restore modal (already permanently disabled via
  `defaults write com.blitterstudio.Amiberry ApplePersistenceIgnoreState -bool YES`,
  but remember it if a fresh machine reproduces the hang).
- Prefer host-side `cp`/`ls`/`diff` on the directory-backed drives over
  typing guest Shell commands; reboot only when a library must reload.
