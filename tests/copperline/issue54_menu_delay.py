#!/usr/bin/env python3
"""Live investigation harness for issue #54 -- "Intuition pulldown menus
don't render immediately -- only appear as the mouse sweeps over them".

The issue's own hypothesis (grounded in tile_hash.h's issue #10 comment):
a just-opened pulldown is a direct-CPU-write render (Intuition drawing
straight onto the screen's RastPort, outside the normal
window/Layers/render-hook path), invisible to any BoardInfo vector --
so no dirty_queue record gets pushed for it at all, and it only becomes
visible over RFB once the periodic tile-hash scan (src/amiga/rfb_server.c,
AMIRFB_TILE_HASH_INTERVAL_US below) happens to reach that tile, up to
~500ms later.

This boots the same amirfb Workbench guest tests/copperline/
run_copperline_test.py uses, via tests/copperline/issue54.local.toml
(adds a third `AmiPilot:` filesys mount pointing at the sibling amipilot
checkout -- see that project's server/README.md "Menus" section) with the
guest's opt-in AmiPilotServer-TCP hook enabled (tests/emulator/guest/
startup.script). It then:

  1. Connects to AmiPilotServer over TCP and LAUNCHes its GTApp fixture,
     which carries "Toggle" (a top-level item) and "Sub NoShortcut" (one
     level deep) specifically as shortcut-less items (see that fixture's
     own src/main.c) -- MENUPICK against either forces AmiPilotServer's
     AmipMenuPickByPointer() path: a genuine synthesized RMB-down, move
     onto the menu title (this is the actual "pulldown opens" moment),
     Delay(~500ms), move onto the item, [Delay(~500ms) once more for a
     sub-item], RMB-up. See that project's server/src/action.c.
  2. Concurrently, on a background thread, holds the ONE allowed RFB
     connection to amirfb open in continuous-incremental-update mode,
     timestamping (host monotonic time, rect) for every FramebufferUpdate
     rect the driver actually sends -- exactly what a real VNC viewer
     would see arrive, no more and no less.
  3. Repeats the MENUPICK gesture several times, and for each, measures
     the delay between the gesture's start and the first RFB update
     covering the window's own screen area afterward.

A near-zero delay on every repeat means the render is already visible to
amirfb's hooks (issue #54 not reproduced, or already fixed by whatever
landed for #28/#53). A delay clustering up near multiples of ~500ms is
the signature the issue's hypothesis predicts: the render was invisible
to every hook, and only the next tile-hash scan tick caught it.

Usage:
    python3 tests/copperline/issue54_menu_delay.py [--repeats N]

Needs the same local setup as run_copperline_test.py (a Kickstart ROM,
copperline/copperline-ctl on PATH) plus tests/copperline/issue54.local.toml
(copy of copperline.local.toml with an extra `AmiPilot:` mount -- see
that file) and a built sibling amipilot checkout (`make docker` in
~/src/amipilot, or a released AmiPilotServer binary) with `build/
AmiPilotServer` and `build/fixtures/GTApp` present.

**Blocked as of 2026-08-11**: two independent guest bsdsocket.library
listeners under Copperline's `--hostsocket-net host` (AmiPilotServer's
own TCP listener here, plus amirfb's RFB listener) didn't serve
independently in live testing -- AmiPilotServer connects fine, but
amirfb's RFB handshake then hangs indefinitely, even on a fresh boot with
no prior probe connection at all. NOT a Copperline bug, though: a
Copperline test case for exactly this scenario (two simultaneous
hostsocket-net-host listeners) passes there, so the real cause is still
open -- something in amirfb's own RFB server, AmiPilotServer, or their
interaction, not yet isolated. Needs a fresh live-test session to pin
down before retrying. Routing AmiPilotServer over Copperline's SERIAL
transport instead was tried as a workaround and rejected: it shares the
guest's one physical serial port with amirfb.card's own unconditional
KPrintF debug logging, corrupting the wire protocol -- avoiding that
needs a specially-built KPrintF-silenced amirfb.card, strictly worse
than just waiting for the real fix.
"""
import os
import sys
import shutil
import subprocess
import tempfile
import threading
import time
import tomllib

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(REPO_ROOT, "tools"))
import rfb_client  # noqa: E402
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from _common import install_card_from_host  # noqa: E402

CONFIG_PATH = os.path.join(REPO_ROOT, "tests", "copperline", "issue54.local.toml")
FLAG_PATH = os.path.join(REPO_ROOT, "build", "out", "amipilot-server.flag")

# issue #66: 5901, not the real 5900 -- see run_copperline_test.py's own
# comment on this same constant for why (Copperline's --hostsocket-net
# host bridges the guest's RFB listener onto a real host socket, which
# can collide with a real VNC/Screen Sharing server already on the host).
RFB_PORT = 5901
AMIPILOT_PORT = 1238  # AmiPilotServer's own TCP listener -- see startup.script
FIXTURE_WINDOW = "GadTools"
AMIRFB_TILE_HASH_INTERVAL_US = 500_000  # src/amiga/rfb_server.c, issue #10/#54

BOOT_FLAGS = ["--cpu", "68020", "--chip", "2M", "--accelerator", "8M",
              "--chipset", "AGA", "--noaudio", "--hostsocket-net", "host",
              "--control", "127.0.0.1:0"]
BOOT_TIMEOUT_S = 90
CONTROL_INFO_TIMEOUT_S = 30
RUN_UNTIL_SECONDS = 600


def connect_rfb_with_retry(host, port, timeout_s):
    """Retries constructing a real rfb_client.Session -- deliberately NOT a
    separate connect-then-close probe first: amirfb's RFB server serves
    one client at a time (tools/rfb_client.py's own Session docstring),
    and a probe that connects and immediately closes before the server's
    own handshake write/read pair completes left the server's next real
    handshake hanging (confirmed live while building this harness -- the
    greeting arrived but the security-types byte never did). Retrying the
    real handshake attempt itself sidesteps that regardless of the exact
    mechanism. AmiPilotServer's own TCP transport has the same shape of
    hazard (tcp.c's listen() backlog is 1) -- see the matching comment at
    this function's own call site."""
    deadline = time.time() + timeout_s
    last_err = None
    while time.time() < deadline:
        try:
            return rfb_client.Session(host, port)
        except (OSError, RuntimeError) as e:
            last_err = e
            time.sleep(1)
    raise TimeoutError(f"RFB handshake with {host}:{port} never completed within "
                        f"{timeout_s}s (last error: {last_err})")


class RfbCapture:
    """Background thread holding the single allowed RFB connection open in
    continuous-incremental-update mode, logging (monotonic_time, x, y, w,
    h) for every rect any FramebufferUpdate carries. Runs purely as a
    passive observer -- no pointer/key injection of its own, so it never
    contends with AmiPilot's genuine input.device-level gesture."""

    def __init__(self, host, port, timeout_s):
        self.sess = connect_rfb_with_retry(host, port, timeout_s)
        # _handshake() leaves a 10s socket timeout, tuned for one-shot CLI
        # use -- this thread deliberately blocks in read_update() across
        # multi-second gaps between picks while nothing on screen is
        # dirty, so a short timeout would misfire as a fatal read error.
        self.sess.sock.settimeout(120)
        self.events = []
        self._lock = threading.Lock()
        self._stop = False
        self._thread = threading.Thread(target=self._run, daemon=True)

    def start(self):
        self.sess.request_update(incremental=False)
        self._drain_one()  # baseline full frame, not itself interesting
        self._thread.start()

    def _drain_one(self):
        for rect in self.sess.read_update():
            if rect["kind"] in ("raw", "hextile"):
                pass  # baseline only

    def _run(self):
        while not self._stop:
            self.sess.request_update(incremental=True)
            t = time.monotonic()
            try:
                rects = self.sess.read_update()
            except (OSError, rfb_client.RfbProtocolError):
                return
            t_arrived = time.monotonic()
            with self._lock:
                for r in rects:
                    if r["kind"] in ("raw", "hextile"):
                        self.events.append((t, t_arrived, r["x"], r["y"], r["w"], r["h"]))

    def stop(self):
        self._stop = True
        self.sess.close()

    def snapshot(self):
        with self._lock:
            return list(self.events)


def first_covering_update(events, after_t, area):
    ax, ay, aw, ah = area
    for (t_req, t_arr, x, y, w, h) in events:
        if t_arr < after_t:
            continue
        if x < ax + aw and x + w > ax and y < ay + ah and y + h > ay:
            return t_arr
    return None


def main():
    repeats = 8
    if "--repeats" in sys.argv:
        repeats = int(sys.argv[sys.argv.index("--repeats") + 1])

    if not os.path.exists(CONFIG_PATH):
        print(f"SKIP: {CONFIG_PATH} not found -- see tests/copperline/README.md "
              f"and copy copperline.local.toml, adding an `AmiPilot:` filesys mount")
        return 0
    with open(CONFIG_PATH, "rb") as f:
        config = tomllib.load(f)
    amipilot_path = next((fs["path"] for fs in config["filesys"] if fs["volume"] == "AmiPilot"), None)
    if not amipilot_path:
        print(f"SKIP: {CONFIG_PATH} has no `AmiPilot` filesys entry")
        return 0
    amipilot_server_bin = os.path.join(amipilot_path, "build", "AmiPilotServer")
    gtapp_bin = os.path.join(amipilot_path, "build", "fixtures", "GTApp")
    if not os.path.exists(amipilot_server_bin) or not os.path.exists(gtapp_bin):
        print(f"SKIP: build AmiPilotServer + GTApp first "
              f"(cd {amipilot_path} && make docker's image with `make amiga fixtures server`)")
        return 0

    for bin_name in ("copperline", "copperline-ctl"):
        if not shutil.which(bin_name):
            print(f"SKIP: {bin_name} not found on PATH")
            return 0

    sys.path.insert(0, os.path.join(amipilot_path, "host"))
    from amipilot import Amipilot  # noqa: E402

    os.makedirs(os.path.dirname(FLAG_PATH), exist_ok=True)
    with open(FLAG_PATH, "w") as f:
        f.write("issue54_menu_delay.py\n")

    install_card_from_host(CONFIG_PATH)

    control_info_fd, control_info_path = tempfile.mkstemp(prefix="copperline-ctl-issue54-")
    os.close(control_info_fd)
    os.remove(control_info_path)

    proc = subprocess.Popen(
        ["copperline", "--config", CONFIG_PATH, *BOOT_FLAGS,
         "--control-info", control_info_path],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    run_until_proc = None
    capture = None
    amip = None
    try:
        deadline = time.time() + CONTROL_INFO_TIMEOUT_S
        while not os.path.exists(control_info_path):
            if time.time() > deadline:
                raise TimeoutError(f"copperline never wrote {control_info_path}")
            time.sleep(0.1)

        run_until_proc = subprocess.Popen(
            ["copperline-ctl", "--info", control_info_path, "run_until",
             f'{{"seconds": {RUN_UNTIL_SECONDS}}}'],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

        # Neither wait deliberately uses a throwaway connect-then-close
        # probe (see connect_rfb_with_retry's docstring): a probe like
        # that against either single-connection-at-a-time server (amirfb's
        # RFB port, AmiPilotServer's TCP listen() backlog of 1 in tcp.c)
        # can itself occupy the one accept/handshake slot and starve the
        # real connection behind it -- confirmed live building this
        # harness. Both waits below retry the REAL handshake instead.
        # Neither wait deliberately uses a throwaway connect-then-close
        # probe (see connect_rfb_with_retry's docstring): a probe like
        # that against either single-connection-at-a-time server can
        # itself occupy the one accept/handshake slot and starve the real
        # connection behind it -- confirmed live building this harness.
        print(f"waiting for AmiPilotServer ({AMIPILOT_PORT})...")
        amip = Amipilot.connect_with_retry("127.0.0.1", AMIPILOT_PORT, deadline_seconds=90)
        print(f"AmiPilotServer: {amip.info.server_version}")

        print(f"waiting for RFB ({RFB_PORT})...")
        capture = RfbCapture("127.0.0.1", RFB_PORT, BOOT_TIMEOUT_S)
        capture.start()
        print("RFB capture started")

        amip.launch(f"AmiPilot:build/fixtures/GTApp")
        window = amip.wait_for_window(FIXTURE_WINDOW, timeout=20)
        area = (window.left, window.top, window.width, window.height)
        print(f"fixture window: {window.title!r} at {area}")

        strip = amip.menu(FIXTURE_WINDOW)
        toggle = strip.find("Toggle")
        subitem = strip.find("Sub NoShortcut")
        if toggle is None or subitem is None:
            print("FAIL: fixture menu strip doesn't have the expected "
                  "shortcut-less items -- did GTApp's menu change?")
            return 1

        targets = [
            ("Toggle (top-level, no submenu)", toggle.menu_num, toggle.item_num, None),
            ("Sub NoShortcut (one level deep)", subitem.menu_num, subitem.item_num, subitem.sub_num),
        ]

        latencies = []
        for i in range(repeats):
            label, menu_num, item_num, sub_num = targets[i % len(targets)]
            time.sleep(1.0)  # let any earlier scan/settle finish first
            t0 = time.monotonic()
            amip.menu_pick(FIXTURE_WINDOW, menu_num, item_num, sub_num)
            t1 = time.monotonic()
            time.sleep(2.0)  # give a couple of tile-hash scan periods to catch up
            events = capture.snapshot()
            t_covered = first_covering_update(events, t0, area)
            if t_covered is None:
                print(f"[{i}] {label}: NO RFB update covering the window arrived within 2s")
                latencies.append(None)
            else:
                delay_ms = (t_covered - t0) * 1000
                print(f"[{i}] {label}: gesture {t1 - t0:.3f}s, "
                      f"first covering RFB update {delay_ms:.1f}ms after gesture start")
                latencies.append(delay_ms)

        measured = [x for x in latencies if x is not None]
        print()
        print(f"AMIRFB_TILE_HASH_INTERVAL = {AMIRFB_TILE_HASH_INTERVAL_US / 1000:.0f}ms "
              f"(src/amiga/rfb_server.c)")
        if measured:
            print(f"{len(measured)}/{len(latencies)} picks got a covering update: "
                  f"min={min(measured):.1f}ms max={max(measured):.1f}ms "
                  f"mean={sum(measured)/len(measured):.1f}ms")
        else:
            print("no picks got a covering RFB update at all within the 2s window")

        amip.quit()
        return 0
    finally:
        if capture is not None:
            capture.stop()
        if amip is not None:
            try:
                amip.close()
            except Exception:
                pass
        proc.terminate()
        try:
            proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
        if run_until_proc is not None and run_until_proc.poll() is None:
            run_until_proc.terminate()
            try:
                run_until_proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                run_until_proc.kill()
                run_until_proc.wait()
        if os.path.exists(control_info_path):
            os.remove(control_info_path)
        if os.path.exists(FLAG_PATH):
            os.remove(FLAG_PATH)


if __name__ == "__main__":
    sys.exit(main())
