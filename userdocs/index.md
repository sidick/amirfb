# AmiRFB

**The network is your graphics card.**

AmiRFB is a Picasso96 virtual graphics card driver (`amirfb.card`) for
classic AmigaOS that exposes the display as a VNC (RFB) server over
TCP/IP. To the Amiga it is an ordinary RTG board: Workbench and
applications open screens on it exactly as they would on a Picasso IV or
a CyberVision. The "monitor" is any VNC client on any platform — and
mouse and keyboard events come back down the same connection, so it is a
complete remote desktop for headless machines, real or emulated.

There is no software to run on the Amiga side beyond the driver itself:
once installed, the RFB server starts with Picasso96 at boot, waits for
your TCP/IP stack to come up, and listens on the standard VNC port. Point
a VNC client at the machine and you are looking at Workbench.

**Status:** pre-release (version 0.1, under active development). The
core is working end-to-end today — a headless boot straight onto the
driver, live Workbench over VNC, full mouse and keyboard control,
clipboard paste from client to Amiga, optional VNC password
authentication — and a shareable test archive exists for trying it.
There has been no formal release yet, and some planned features (ZRLE
encoding, Amiga-to-client clipboard copy, a preferences editor) are
still to come; the documented limits are stated honestly on each page
rather than left as silent gaps.

## Where to start

- **New user?** Read [Installation](Installation.md), then
  [Getting Started](Getting-Started.md) for your first connection.
- **Setting a password, capping memory use, or picking screen modes?**
  See [Configuration](Configuration.md).
- **Something not working?** See
  [Troubleshooting and FAQ](Troubleshooting-and-FAQ.md) — including the
  safe-mode switch that gets you your display back if the machine boots
  onto a driver you can't see.
- **Building from source or hacking on the driver?** See
  [Building and Testing](Building-and-Testing.md).

## Documentation

| Page | What it covers |
|------|-----------------|
| [Installation](Installation.md) | Requirements, the install script, what goes where, and the mandatory reboot |
| [Getting Started](Getting-Started.md) | Booting onto AmiRFB and connecting your first VNC client |
| [Configuration](Configuration.md) | The `PASSWORD`, `PORT` and `MAXMEM` ToolTypes, the `MAXMEM` and `SAFEMODE` environment variables, screen modes, and what is deliberately not configurable |
| [Troubleshooting and FAQ](Troubleshooting-and-FAQ.md) | Recovery, known-benign warnings, client quirks, security notes, and current limitations |
| [Building and Testing](Building-and-Testing.md) | Make targets, the portable RFB core, and notes for driver hackers |
| [Changelog](Changelog.md) | Release history (none yet — 0.1 is in development) |
