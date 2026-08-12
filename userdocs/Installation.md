# Installation

## Requirements

- **AmigaOS 3.0 (V39) or later**, on a **68020 or better** — the same
  floor as Picasso96 itself. Tested through OS 3.2. On real hardware a
  68030/50 or faster is recommended for a comfortable 16-bit desktop; a
  stock 68020 works but is honestly documented as slow.
- **Picasso96 installed and working.** The free 2.1b release
  (`rtg.library` v40.x) is the supported baseline; the licensed iComp
  P96 3.x releases also work.
- **A TCP/IP stack** with `bsdsocket.library` — Roadshow, AmiTCP or
  Miami. The stack does not need to be running before the driver loads:
  the server waits patiently for it to appear, so ordinary
  start-network-from-User-Startup setups are fine.
- **Fast RAM.** 8MB or more is recommended. An 800×600 16-bit screen's
  shadow framebuffer alone is about 940KB, and the driver reserves a
  memory arena sized to your machine at boot (configurable — see
  [Configuration](Configuration.md)).

## What gets installed

The test archive (`AmiRFB-test.lha`) contains a plain AmigaDOS install
script. From a Shell, `cd` into the extracted drawer and run:

    Execute Install

It performs these steps — listed here so you can do (or undo) them by
hand:

| File | Destination | Purpose |
|------|-------------|---------|
| `amirfb.card` | `Libs:Picasso96/` | The driver itself; Picasso96 scans this drawer at boot |
| `Picasso96Settings` | `Devs:Picasso96Settings` | The mode database defining the AmiRFB screen modes. **Required** — without it no AmiRFB resolution is offered at all. Your existing file is backed up to `Devs:Picasso96Settings.amirfb-bak` first |
| `AmiRFBMon.info` | `Devs:Monitors/` | Icon for the monitor entry. The monitor *program* is not shipped: the script clones the standard Picasso96 monitor stub from one you already have (uaegfx, Picasso IV, CyberVision …) and gives it this icon |
| `ScreenMode.prefs` | `ENVARC:Sys/` | *Optional* — makes Workbench boot directly onto AmiRFB at 800×600 in 16-bit, which is what you want on a headless machine |

If you manage your system by hand rather than running the script, the
table above is the complete recipe.

> **One RTG board at a time.** AmiRFB as the machine's only Picasso96
> board is the supported configuration. Running it alongside another
> P96 board — in particular an emulated `uaegfx` board under
> UAE/amiberry — is untested: AmiRFB borrows uaegfx's board identity,
> so P96 can associate the wrong settings with the wrong board, and the
> install script replaces `Devs:Picasso96Settings` outright, which
> discards any other board's modes (your original is kept as
> `Devs:Picasso96Settings.amirfb-bak`). In an emulator, disable the
> built-in RTG board when using AmiRFB.

## Reboot

**Reboot after installing.** Picasso96 loads `.card` drivers and runs
`Devs:Monitors/` at boot only; nothing takes effect until then.

If you installed the optional `ScreenMode.prefs`, the machine comes up
with Workbench already on the AmiRFB display — carry on to
[Getting Started](Getting-Started.md) and connect a client. If not, open
the ScreenMode preferences on your existing display and pick an
`AmiRFB:` mode yourself.

> **Before going headless:** do one reboot with a real display still
> attached and confirm you can connect. If a machine ever boots onto
> AmiRFB and you *can't* reach it, the `SAFEMODE` switch and Early
> Startup Control both get you back — see
> [Troubleshooting and FAQ](Troubleshooting-and-FAQ.md).
