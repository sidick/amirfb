# Configuration

AmiRFB is deliberately light on knobs. Its own settings live in two
places: **ToolTypes on the monitor icon** (`Devs:Monitors/AmiRFBMon`)
and **environment variables** under `ENVARC:AmiRFB/`. Screen modes are
not configured in the driver at all — they come from the standard
Picasso96 mode database.

## Monitor icon ToolTypes

Select `Devs:Monitors/AmiRFBMon`, choose Icons → Information, and edit
the ToolTypes list. Entries shipped in parentheses are **inactive
examples** — remove the parentheses to enable one. Changes take effect
at the next reboot.

The ToolTypes read by AmiRFB itself:

| ToolType | Meaning |
|----------|---------|
| `PASSWORD=<secret>` | Enables VNC password authentication. Ships as the inactive example `(PASSWORD=changeme)`. When set, every client must give this password; when absent, connections are accepted without one. Standard VNC authentication uses only the **first 8 characters**. After 5 consecutive wrong passwords the server delays further connection attempts by 3 seconds each |
| `PORT=<number>` | TCP port the server listens on, 1–65535. Ships as the inactive example `(PORT=5901)`. When absent or invalid, the server uses **5900**, the standard VNC port |
| `MAXMEM=<KB>` | Size, in **KB**, of the fast-RAM arena the driver reserves for its framebuffer memory. Ships as the inactive example `(MAXMEM=8192)`. Clamped between 2048 (2MB) and 32768 (32MB). Takes precedence over the `ENVARC:AmiRFB/MAXMEM` variable below; when absent or invalid, that variable or the default applies |

The other ToolTypes on the icon (`BOARDTYPE`, `FBWIDTH`, `FBHEIGHT`,
`IGNOREMASK`, `FAKENATIVEMODES`, …) are standard Picasso96 monitor
settings read by P96 itself, preset to correct values — leave them alone
unless you know what you are doing. One is worth knowing about:

- **FAKENATIVEMODES=Yes** (P96's own feature, ships as `No`) redirects
  programs that try to open native-chipset (OCS/AGA) screens onto a
  640×480 board mode instead — useful on a headless machine where a
  native screen would be invisible. Confirmed working with AmiRFB.

## Environment variables

Set these with `Echo`, e.g. `Echo 8192 >ENVARC:AmiRFB/MAXMEM`. They are
read at boot, so changes need a reboot; delete the file to unset.

| Variable | Meaning |
|----------|---------|
| `ENVARC:AmiRFB/MAXMEM` | The same setting as the `MAXMEM` ToolType, with the same units and limits, used when the ToolType is not set. With neither set, the driver takes **a quarter of the largest free fast-RAM block** |
| `ENVARC:AmiRFB/SAFEMODE` | Its mere **existence** (content ignored) disables the driver at the next boot: the board never registers and Workbench falls back to any other display. Arm with `Echo 1 >ENVARC:AmiRFB/SAFEMODE`, disarm by deleting the file. Your parachute for headless experiments |

## Screen modes

Modes come from `Devs:Picasso96Settings` (the file the installer put in
place), not from the driver, and appear in ScreenMode preferences as
`AmiRFB:800x600` and friends. The shipped database defines nine
resolutions — 800×600, 640×480, 1024×768, 960×540, 1280×720, 640×512,
640×400, 640×256, 640×200 — each available at 8-bit (256 colours) and
16-bit (high colour) on the Colors slider. To add or remove modes, edit
the database with Picasso96's own `P96Prefs`/`Picasso96Mode` tooling as
you would for any other board.

## What is deliberately not configurable

- **The listening interface.** The server listens on all interfaces (the
  port itself is configurable, see `PORT` above). To firewall or forward
  it, do so in your TCP/IP stack or router.
- **The mode list ceiling.** Maximum geometry is 1280×768; larger modes
  in the database will not attach.
- **Free mode negotiation.** Clients cannot resize the Amiga desktop
  from their end (`SetDesktopSize` is politely declined); mode choice
  always belongs to the Amiga.
