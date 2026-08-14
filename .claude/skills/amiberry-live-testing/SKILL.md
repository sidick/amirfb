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

**One-time per test-guest-disk setup (issue #66): enable the PORT
ToolType so this session listens on 5901, not the real 5900.**
amiberry's own bsdsocket emulation bridges the guest's RFB listener
straight onto a REAL host socket (same as Copperline's
`--hostsocket-net host`) — a live-test session on the standard port can
silently collide with an already-running real VNC/Screen Sharing server
on the host (confirmed live: one such collision ate a test guest's own
bind() attempts entirely, with no useful error visible on the guest
side). The monitor icon at `<DH0>/Devs/Monitors/AmiRFBMon.info` ships
with `(PORT=5901)` present but inactive (parens = disabled, matching
`PASSWORD`'s own convention); enable it once with:
```
python3 tools/patch_tooltype.py <DH0>/Devs/Monitors/AmiRFBMon.info "(PORT=5901)" "PORT=5901"
```
After that it's active for every future boot of this same guest disk —
no need to repeat it per session. `tools/rfb_client.py`'s own default
port already assumes 5901.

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
amirfb: AmirfbServerTask: listening on port 5901
```

## 2. Reboot onto the new card

`reset_emulation` with `hard: true` (MCP tool). Soft reset is not
enough to guarantee the card is re-read from disk. `warpboot=true` is
set in the config, so boot completes in seconds; wait for the
`listening on port` serial line rather than sleeping a fixed time.

**If a single amiberry process has been through repeated *hard*
resets, `reset_emulation` can become extremely slow or hang outright**
(both confirmed occurrences were hard resets specifically, per this
section's own advice above -- soft-reset degradation not tested, likely
moot since a card change always needs a hard reset anyway). Confirmed
live twice, at very different scales: 2026-07-27, ~22 hours and dozens
of resets on a v3 process (20+ minute waits, sometimes never
completing); same day, only 4-5 resets within about an hour on a v2
process (single-digit-second boots degrading to 9+ minutes, still
climbing when killed). **Don't assume a "few resets" is safe** -- the
threshold isn't reliably many-hours/dozens-of-resets, it can trigger
much sooner depending on the config/guest. This is a real amiberry/host
issue, not the guest or the driver being tested -- confirmed by swapping
only the process (kill + fresh launch, no other change) and watching
the same build/disk-state go from 9+ minutes back to single-digit
seconds. (An earlier version of this note pointed at task #48 as a
"separate, guest-side slowness" -- that turned out to likely be this
same phenomenon all along, see #48/#55's history; don't assume a
guest-side explanation for slow boots without ruling this out first.)
Symptom: the process sits in `Ss` (sleeping, not computing) via
`ps -o pid,pcpu,stat -p <pid>`, and its actual current log file
(`list_logs`/`get_log_content` -- **make sure you're reading the log
matching the CURRENT pid's start time, not a stale one from an earlier
launch**; `ps -o etime` gives the process age to match against) shows
no new lines for a long stretch despite a reset having been triggered.
Likely tied to the log file itself growing large from accumulating
output across every reset in one continuously-running process, though
not fully root-caused, and evidently not requiring the file to get
anywhere near as large as originally observed (11.8MB) to start
mattering.

**The fix: kill the process and do a genuinely fresh launch
(`launch_and_wait_for_ipc`), not another in-process `reset_emulation`.**
Confirmed live, repeatedly: a fresh process reaches `listening on port`
in single-digit seconds, versus the same exact build/disk-state
taking minutes-to-indefinite on an already-reset process. **When
comparing boot times or timing anything reset-sensitive (e.g. testing
whether some on-disk change affects boot speed), use a fresh launch for
every trial, not a reset** -- reusing one process across multiple
timed trials silently confounds the comparison with this degradation,
regardless of how few resets you think you've done. If a boot is taking
much longer than a handful of seconds, don't keep waiting on more
resets of the same process -- kill it and relaunch fresh instead.

## 3. Verify over RFB — the host display is NOT the test

amiberry's bsdsocket emulation maps guest sockets onto host sockets, so
the guest's listener is directly reachable at `127.0.0.1:5901` (or
`:5900` if the PORT ToolType above hasn't been enabled on this guest
disk yet).

**A black emulator window / black `runtime_screenshot_view` is the
expected success state**, not a failure: when Workbench boots onto our
virtual board there is nothing on the host-visible display — the RFB
stream *is* the display. Judge the test by the RFB frame, not the
emulator window. (The screenshot is still useful for spotting boot
failures: if you can see Workbench or a requester on the *host* screen,
the guest is NOT on our board.)

`tools/rfb_client.py` is a reusable RFB client for exactly this: no real
VNC viewer needed, and it doubles as a pointer-injection driver for
GUI-automation tests (clicks, drags, the Intuition menu-hold gesture).
It requests a 32bpp truecolour pixel format (not the server's native
16bpp R5G6B5) and converts server-side, so it works regardless of what
mode is active. **Only one RFB client can be connected at a time** --
check `lsof -nP -iTCP:5901` (or `:5900` on an unpatched guest disk)
before connecting if a real viewer (e.g. TigerVNC) might already be
attached; a hung connection attempt usually means that, not a driver
problem.

```
python3 tools/rfb_client.py screenshot out.ppm       # full-frame grab
python3 tools/rfb_client.py click <x> <y>
python3 tools/rfb_client.py drag <x1> <y1> <x2> <y2>
python3 tools/rfb_client.py menu <barX> <barY> <itemX> <itemY>   # right-button hold gesture
```

Convert the PPM for viewing: `sips -s format png out.ppm --out out.png`
(macOS) or ImageMagick's `convert`. Correct geometry and sharp text in
the screenshot proves the stride/mode-detection path; smeared diagonal
garbage means a stride mismatch.

For a bare protocol-level check without the tool (e.g. debugging the
tool itself), the handshake is: read `RFB 003.008`, send
`RFB 003.008\n`; security type 1 (None) unless a `PASSWORD=` ToolType
is active on the monitor icon; ClientInit (shared=1); ServerInit gives
width/height (must match the active mode, 800×600 default) and name
`AmiRFB`. A non-incremental FramebufferUpdateRequest for the full
screen should return one Raw rect with substantially non-zero content
(plus a Cursor pseudo-rect, encoding −239, if advertised).

## 4. Clean up

- Stop the background serial capture task.
- Restore the backed-up card only if the new one is broken; otherwise
  the installed card should stay in sync with what was just verified.

## Known display-lag artifact during held-button drags

Holding a pointer button down through a sustained drag (e.g. the `menu`
gesture above, or a window resize/scroll drag) can make the destination
region render solid black in an RFB screenshot taken while the button
is still held -- even after waiting several seconds. It clears up once
the button is released and something else triggers a redraw (e.g. a
click). Confirmed live (2026-07-26): a real VNC viewer (TigerVNC)
showed this same lag independently of `tools/rfb_client.py`, so it's
not a bug in the tool's screenshot decoding -- Simon confirmed it's a
known, pre-existing issue, not yet root-caused. Don't mistake a black
region during a held-button gesture for "no items in this menu" or a
crash; release and re-grab (or just wait longer) before concluding
anything about on-screen content.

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
