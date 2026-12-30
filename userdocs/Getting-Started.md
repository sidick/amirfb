# Getting Started

You have installed the driver and rebooted
(see [Installation](Installation.md)). Now connect to it.

## Connect a VNC client

By default the server listens on the standard VNC port, **TCP 5900**, on every
interface, as soon as your TCP/IP stack is up. From any machine on the
network:

- **macOS:** Finder → Go → Connect to Server → `vnc://<amiga-ip>` (the
  built-in Screen Sharing client), or use TigerVNC / RealVNC.
- **Linux / Windows:** any RFB 3.3/3.7/3.8 client — TigerVNC, Remmina,
  RealVNC, UltraVNC, or noVNC in a browser via websockify.

If no password is configured (the default), the client connects straight
in. If you have set one, the client asks for it — see
[Configuration](Configuration.md).

## What you should see

- **A live Workbench desktop** if a screen is already open on the AmiRFB
  display — with the real Amiga mouse pointer, rendered client-side.
- **An "AMIRFB — no Amiga screen active" splash** if the driver is
  installed but nothing has opened a screen on it yet. That's the server
  telling you it is alive; open ScreenMode preferences on the Amiga and
  pick an `AmiRFB:` mode, and the desktop appears.

Mouse and keyboard work immediately: clicks, drags, all three buttons,
and real key down/up events through your Amiga keymap. The **Super /
Windows / Command keys act as the left and right Amiga keys**, so
Amiga-key shortcuts work from any keyboard.

Text copied on your desktop can be **pasted into the Amiga**: when your
VNC viewer sends its clipboard (most do so automatically on copy, or
with an explicit "send clipboard" action), the text lands on the
Amiga's clipboard as standard FTXT — paste it in any
clipboard-aware Amiga application as usual. Line endings are converted
for you, and pastes larger than 16KB are ignored rather than
truncated. The other direction (copying on the Amiga and pasting on
your desktop) is not implemented yet.

## Screen mode switches

When the Amiga switches modes (a game opens its own screen, you change
ScreenMode preferences), the client follows automatically if it supports
desktop resizing — essentially all modern clients do. A client with no
resize support is disconnected on a mode switch; just reconnect and it
picks up the new geometry.

## Things to know up front

- **One client at a time.** A second connection has to wait until the
  first disconnects.
- **No clipboard sync and no scroll wheel yet** — both are on the plan.
- **Don't expose port 5900 to an untrusted network.** VNC password
  authentication is available but the session is not encrypted; on
  anything but a trusted LAN, tunnel it (e.g. over SSH from a gateway
  box). See [Troubleshooting and FAQ](Troubleshooting-and-FAQ.md).
