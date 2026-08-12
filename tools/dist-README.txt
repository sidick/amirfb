AmiRFB -- test build
====================

This is a work-in-progress build of AmiRFB, a Picasso96 card driver that
serves the Amiga's display as a VNC (RFB) server over TCP/IP, plus
keyboard/mouse input injection. It's shared for hands-on testing with
someone who already knows their way around Amiga system setup -- this
is NOT a polished release (no installer, no icons, no docs bundle).

What's in this archive
-----------------------
  amirfb.card          The driver itself.
  Picasso96Settings    Tells Picasso96 about this board's supported
                        modes: 800x600, 640x480, 1024x768, 960x540
                        (quarter-1080p, scales cleanly 2x to 1920x1080),
                        1280x720, and the native-geometry sizes 640x512/
                        400/256/200 -- each in both 16-bit and 8-bit/
                        256-colour (18 modes total).
                        Required -- without it the driver still runs,
                        but no usable resolution is offered at all.
  ScreenMode.prefs     A known-good ScreenMode prefs file that makes
                        Workbench boot straight onto the driver's
                        800x600/16-bit mode. Optional -- see step 5.
  AmiRFBMon.info       The Workbench icon (ToolTypes: BOARDTYPE=amirfb
                        etc) for the monitor that makes P96 load the card
                        at boot. Just the icon -- the monitor *program*
                        can't be redistributed (it's third-party), so the
                        Install script clones one from your own Picasso96
                        install; see step 3.
  Install              A quick AmigaDOS install script (not a real
                        installer). `Execute Install` from this drawer.
  README.txt           This file.

Prerequisites (assumed already set up on your end)
---------------------------------------------------
  - AmigaOS/Workbench 3.0 or later, 68020+ (real Amiga or an emulator
    such as Amiberry). Tested through OS 3.2.
  - Picasso96 already installed (the free 2.1b release is what this
    was developed against; a fresh/stock rtg.library install is fine).
  - A working bsdsocket.library-compatible TCP/IP stack (Roadshow,
    AmiTCP, Miami, ...) with the machine reachable on your network.
  - 8MB+ RAM recommended for the 800x600/16-bit mode this build is
    fixed to (the shadow framebuffer alone is ~940KB).

Install
-------
  Quick path: from a Shell, cd into this drawer and run `Execute Install`
  -- it does steps 1-3 below (and offers step 5's boot-onto-800x600). It's
  a plain test script, not a real installer; the manual steps are here too
  if you'd rather do it yourself or see exactly what it touches.

  1. Copy amirfb.card to Libs:Picasso96/
  2. Copy Picasso96Settings to Devs:Picasso96Settings (if you already
     have a Devs:Picasso96Settings from another board, don't overwrite
     it blindly -- ask, since merging two boards' settings by hand
     isn't documented here yet).
  3. Give P96 a monitor so it actually loads the card at boot:
       - Duplicate any existing Picasso96 monitor from Devs:Monitors/
         (e.g. Altais, uaegfx, PicassoIV, ...) to Devs:Monitors/AmiRFBMon.
         We can't ship a monitor program -- they're third-party -- but any
         one of yours works as the loader; it's the ToolTypes that matter.
       - Copy the included AmiRFBMon.info to Devs:Monitors/AmiRFBMon.info
         so AmiRFBMon carries BOARDTYPE=amirfb (and the board's other
         ToolTypes). This icon is ours, so it's in the archive; the
         Install script does both of these for you.
  4. Reboot. P96 scans Libs:Picasso96/ for card drivers and runs the
     Devs:Monitors/ files at boot, so a newly-copied .card + monitor need
     a reboot to be picked up -- just dropping the files in isn't enough.
  5. After rebooting, open Workbench's own Prefs/ScreenMode. You
     should see 18 new mode entries from this driver (the resolutions
     listed above, each in 16-bit and 8-bit, listed as "AmiRFB:800x600"
     etc). The
     8-bit variants redraw roughly twice as fast (half the bytes per
     pixel) at the cost of a 256-colour palette -- worth trying on
     slower machines/links; the smaller native-geometry modes
     (640x256/200) are the fastest of all. Select the
     one you want and click:
       - Use   to switch to it live, for that session only (easiest
                way to try it out -- reboot or pick your old mode to
                go back to normal).
       - Save  to make Workbench boot directly onto it every time from
                then on (this is what the included ScreenMode.prefs
                does too, for 800x600 specifically -- see below). Only
                do this once you're happy things work, since it
                changes your default boot screen.

  Alternative to step 5's "Save" (800x600 only): if you'd rather not
  drive the Prefs editor yourself, just copy the included
  ScreenMode.prefs to ENVARC:Sys/ScreenMode.prefs and reboot -- same
  effect, pre-made. To undo it, delete that file (from another disk /
  the CLI if the machine won't boot interactively for some reason) and
  reboot again.

Recovery
--------
  If you're about to try something that might leave the display
  unusable (a new ScreenMode, testing on real hardware, etc.), you can
  pre-arm a safe-mode flag from a working session: create an empty file
  at ENVARC:AmiRFB/SAFEMODE (e.g. `Echo 1 >ENVARC:AmiRFB/SAFEMODE`) and
  reboot. The driver then skips registering the board entirely --
  Workbench falls back to whatever other display is available, same as
  if the driver weren't installed at all. Delete the file and reboot
  again to go back to normal.

  This only helps if you can still reach a Shell *before* the boot that
  causes trouble -- it's not a fix for "already stuck, no way in". For
  that, the machine's own Early Startup Control (hold both mouse
  buttons at boot) still works: disable amirfb.card from there, same as
  any other card driver.

Headless machines: FakeNativeModes
-----------------------------------
  Some software (games, demos, some Workbench setups) insists on opening
  a native Amiga chipset screen (PAL/NTSC) rather than a P96/RTG screen,
  which is a problem if the machine has no real display attached -- that
  software's screen would be invisible over VNC.

  P96 itself has a fix for this: a "FakeNativeModes" mode, set per
  monitor via a ToolType. When enabled, P96 transparently redirects
  native chipset screen opens onto a 640x480 board mode instead -- no
  driver changes needed, and confirmed working with this build.

  It ships OFF (Devs:Monitors/AmiRFBMon.info has FAKENATIVEMODES=No) so
  it doesn't surprise you if you still have a real display plugged in
  too. If the machine is genuinely headless, turn it on:
    1. Open Devs:Monitors/AmiRFBMon's icon Information window (Workbench
       Icons menu, or Info from a Shell).
    2. Change the FAKENATIVEMODES=No ToolType to FAKENATIVEMODES=Yes.
    3. Save, then reboot.
  From then on, anything that would have opened a native chipset screen
  shows up over VNC at 640x480 instead. Set it back to No (and reboot)
  to undo.

Connect
-------
  Point any VNC client at <the Amiga's IP address>:5900. By default no
  password is required; to require one, un-parenthesise the
  (PASSWORD=changeme) ToolType on Devs:Monitors/AmiRFBMon's icon, set
  your own value, and reboot (standard VNC authentication -- only the
  first 8 characters count). Even with a password the session isn't
  encrypted, so don't expose this port outside a network you trust.

  Known rough edges in this build:
  - 18 fixed modes only (the resolutions above, each at 16-bit and
    8-bit) -- no free mode negotiation yet.
  - AutoScroll (ScreenMode Prefs' "virtual desktop bigger than the
    screen, panned as the mouse hits the edge") is deliberately NOT
    supported -- since you can already pick from 18 modes/depths, or
    add your own to Picasso96Settings, a virtual desktop wouldn't add
    anything this board needs. On a licensed iComp P96 install the
    oversized screen simply refuses to open; on the free release
    (which can't refuse it) the driver instead serves the whole
    virtual desktop width at once, unscrolled. Leave AutoScroll
    unchecked in ScreenMode Prefs.
  - On the 8-bit screen, the mouse pointer shown over VNC doesn't
    update its shape/colours (it keeps whatever was last captured on a
    16-bit screen); everything else works, including palette changes.
  - TigerVNC on macOS Retina displays has a known client-side scaling
    bug (unrelated to this driver -- github.com/TigerVNC/tigervnc,
    issue #805) that can make the picture look oddly anchored/sized;
    try a different client if you hit that.

Feedback
--------
  Whatever goes wrong (or right), let me know -- screenshots of
  anything that looks corrupted are especially useful, along with
  what you clicked/typed right before it happened.
