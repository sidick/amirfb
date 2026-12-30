# Troubleshooting and FAQ

## Recovery: the machine boots onto AmiRFB and I can't reach it

Two ways back, in order of preference.

**Safe mode.** If you can still get any access at all (another screen,
serial, a network file share), create the flag file and reboot:

    Echo 1 >ENVARC:AmiRFB/SAFEMODE

Its mere existence makes the driver stand down at boot — the board never
registers and Workbench falls back to any other display. Delete the file
to re-enable.

**Early Startup Control.** Hold **both mouse buttons** during a reboot,
and disable `amirfb.card` from the boot menu's expansion board list.
This works even with no OS access at all.

Prevention beats cure: before going headless, do one reboot with a real
display attached and confirm a client can connect.

## I connect but see a splash screen, not Workbench

The "AMIRFB — no Amiga screen active" splash means the server is running
fine but no screen has been opened on the AmiRFB display yet. Open
ScreenMode preferences on the Amiga and select an `AmiRFB:` mode. To
boot straight onto the driver, install the shipped `ScreenMode.prefs`
(see [Installation](Installation.md)).

## I can't connect at all

- **Is the TCP/IP stack up?** The server waits (retrying with a backoff)
  until `bsdsocket.library` is available, so it may simply not be
  listening yet — nothing needs restarting, it will appear on its own.
- **Right port?** TCP 5900, display `:0`, unless you set a `PORT`
  ToolType (see [Configuration](Configuration.md)).
- **Another client connected?** Only one client is served at a time; a
  second connection waits until the first disconnects.

## "Intuition attempting to reset the Workbench screen, please close: AmigaDOS, Software Failure"

**Benign, and not an AmiRFB bug** — it is Workbench updating its screen
mode while something holds a pending lock. The RFB server keeps working
correctly (accepting connections, serving frames) while this requester
is up. Close the windows it names and let it proceed.

## The picture looks wrongly scaled or oddly anchored in TigerVNC on a Mac

A known **client-side** bug in TigerVNC's macOS Retina scaling
(TigerVNC issue #805). Use macOS's built-in Screen Sharing
(`vnc://<amiga-ip>` from Finder's Connect to Server) or another client.

## 8-bit (256-colour) screens look right but behave differently

8-bit CLUT screens are fully supported but currently second-class:
updates fall back to the slower Raw encoding, and the **mouse pointer
image does not update** while a CLUT screen is frontmost (the client
keeps the last shape captured on a 16-bit screen). For day-to-day use,
prefer a 16-bit mode.

## Is it safe to expose to the internet?

No. Set a `PASSWORD` ToolType (see [Configuration](Configuration.md)) on
any network you don't fully control — but even with it, classic VNC
authentication is weak by modern standards and the session itself is
**not encrypted**. Keep port 5900 on a trusted LAN, or tunnel it over
SSH/WireGuard from a gateway machine. Brute-forcing is at least slowed
down: after 5 consecutive failed passwords the server delays further
attempts by 3 seconds each.

## Current limitations (honest list)

- **One RTG board at a time.** AmiRFB is only supported as the machine's
  sole Picasso96 board. It borrows the `uaegfx` board identity (needed
  for P96 to attach screen modes at all), so running it alongside
  another P96 board — especially an emulated uaegfx board under
  UAE/amiberry — can attach the wrong settings to the wrong board, and
  the installer's `Picasso96Settings` replaces any other board's modes.
  Untested and unsupported; disable the emulator's built-in RTG board.
- **One VNC client at a time** (a shared-session request is accepted but
  treated as exclusive).
- **No clipboard synchronisation** in either direction, and **no scroll
  wheel** — both planned.
- **No ZRLE/Tight encodings** — Raw, CopyRect, RRE and Hextile are what
  is offered today; on a LAN, Hextile on a 16-bit screen is perfectly
  usable.
- **AutoScroll / virtual desktops (a screen larger than the visible
  mode) are deliberately unsupported.** On iComp P96 3.3.1+ such a
  screen simply refuses to open; on the free P96 the whole oversized
  width is served at once, unscrolled.
- **Fixed mode list, 1280×768 ceiling** — see
  [Configuration](Configuration.md).
- Clients that insist on a colour-map (palette) wire format are not
  supported; every mainstream client negotiates true-colour.

## Where do I report a bug?

At the [GitHub issue tracker](https://github.com/sidick/amirfb/issues).
The driver's exact build is embedded in its version string — run
`Version Libs:Picasso96/amirfb.card FULL` and include the output (it
carries the git commit of the build).
