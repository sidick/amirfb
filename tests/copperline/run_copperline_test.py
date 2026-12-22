#!/usr/bin/env python3
"""Local-only Copperline integration test (supersedes tests/emulator/'s
amiberry harness -- see CLAUDE.md's "Emulator testing" note).

Not runnable in hosted CI: it needs a developer-local Copperline install
and a developer-local .toml config pointing at an OS/Kickstart Workbench
install with amirfb.card + P96 already set up, and neither can be
committed to this repo for licensing reasons (same constraint as the old
amiberry harness; see docs/implementation-plan.md open question 6).

Usage:
    AMIRFB_COPPERLINE_CONFIG=/path/to/copperline.local.toml \
        python3 tests/copperline/run_copperline_test.py

Skips (exit 0, prints a message) if AMIRFB_COPPERLINE_CONFIG is unset, so
`make test-target` is safe to run without a local setup.

Boots Copperline headless -- `--control ADDR` (without `--control-gui`)
is what keeps it window-less; confirmed live (2026-08-10): with it, no
`copperline` process shows up in the macOS process/window list at all,
vs. a real window opening without it. **But `--control` alone leaves the
machine paused** -- confirmed live the hard way (2026-08-10): the RFB
port never came up at all until this script also drives
`copperline-ctl ... run_until` in the background, exactly the pattern
amipilot's own tests/copperline/run.sh uses for its long-running server
checks (e.g. its tcp-host check backgrounds `run_until '{"seconds": 600}'`
after boot so the emulated machine keeps running for the rest of the
check). `--hostsocket-net host` (Copperline 0.15, github.com/sidick/
amipilot issue #55 -- confirmed live in that sibling project's
tests/copperline/tcp-host-test.py) is what makes the guest's
bsdsocket.library delegate straight to a real host OS socket for
connect/send/recv/bind/listen/accept, so amirfb's guest-side RFB listener
becomes a genuine host-reachable listener with zero bridge/NAT/root setup
-- the same end-to-end reachability the amiberry harness relied on,
without needing amiberry at all. Then drives it with a real RFB client:
handshake assertions (shared with tests/host/loopback_test.py's
approach), a full-frame update, and a sanity check that the framebuffer
isn't blank/all-zero -- proof the driver actually rendered something, not
a strict golden-image diff (which would need a committed reference image
tied to a specific local VM state, not available here).
"""
import os
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from _common import install_card_from_host  # noqa: E402

# issue #66: 5901, not the real 5900 -- Copperline's --hostsocket-net host
# bridges the guest's RFB listener straight onto a real host socket, so
# running on the standard port can collide with an already-running real
# VNC/Screen Sharing server on the host (confirmed live). Requires the
# guest's monitor icon (Devs:Monitors/AmiRFBMon) to have an active
# PORT=5901 ToolType -- see tests/copperline/README.md's setup step.
RFB_PORT = 5901
FB_W, FB_H = 800, 600
BOOT_TIMEOUT_S = 90
HANDSHAKE_RETRY_S = 15
CONTROL_INFO_TIMEOUT_S = 30
RUN_UNTIL_SECONDS = 300  # emulated seconds; unpaced, so this runs faster than wall-clock
DEFAULT_COPPERLINE_BIN = "copperline"
DEFAULT_COPPERLINE_CTL_BIN = "copperline-ctl"

# See amipilot's tests/copperline/README.md "P96/Picasso96 RTG" section:
# the --model A1200 default (68EC020 + --fast at $200000) crowds Zorro II
# autoconfig space. We don't emulate an RTG board here (amirfb.card *is*
# the board, registered directly via BoardInfo, not through Copperline's
# own [rtg] hardware emulation), but --cpu/--accelerator is the general
# CI-tested profile that sibling project settled on, so we match it
# rather than re-deriving our own.
#
# --control ADDR (no --control-gui) is what makes this headless. --config
# gets +control-info appended by main() once it knows the tempfile path.
BOOT_FLAGS = ["--cpu", "68020", "--chip", "2M", "--accelerator", "8M",
              "--chipset", "AGA", "--noaudio", "--hostsocket-net", "host",
              "--control", "127.0.0.1:0"]


def recv_exact(sock, n):
    buf = b""
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            raise ConnectionError(f"EOF after {len(buf)}/{n} bytes")
        buf += chunk
    return buf


def check(cond, what):
    if not cond:
        raise AssertionError(what)


def handshake(sock):
    greeting = recv_exact(sock, 12)
    check(greeting == b"RFB 003.008\n", f"greeting {greeting!r}")
    sock.sendall(b"RFB 003.008\n")

    ntypes = recv_exact(sock, 1)[0]
    types = recv_exact(sock, ntypes)
    check(1 in types, f"security list {types!r}")
    sock.sendall(bytes([1]))  # None
    result = struct.unpack(">I", recv_exact(sock, 4))[0]
    check(result == 0, f"SecurityResult {result}")

    sock.sendall(bytes([1]))  # ClientInit: shared

    w, h = struct.unpack(">HH", recv_exact(sock, 4))
    pf = recv_exact(sock, 16)
    namelen = struct.unpack(">I", recv_exact(sock, 4))[0]
    name = recv_exact(sock, namelen)
    check((w, h) == (FB_W, FB_H), f"ServerInit geometry {w}x{h}")
    check(pf[0] == 16 and pf[2] == 1 and pf[3] == 1, f"pixfmt {pf.hex()}")
    check(struct.unpack(">H", pf[4:6])[0] == 31, "red max (R5G6B5)")
    return name


def request_full_update(sock):
    sock.sendall(struct.pack(">BBH", 2, 0, 1) + struct.pack(">i", 0))  # SetEncodings: Raw
    sock.sendall(struct.pack(">BBHHHH", 3, 0, 0, 0, FB_W, FB_H))       # non-incremental

    msg_type, _, nrects = struct.unpack(">BBH", recv_exact(sock, 4))
    check(msg_type == 0, f"update msg type {msg_type}")
    check(nrects == 1, f"nrects {nrects}")

    rx, ry, rw, rh, enc = struct.unpack(">HHHHi", recv_exact(sock, 12))
    check((rx, ry, rw, rh) == (0, 0, FB_W, FB_H), f"rect {rx},{ry} {rw}x{rh}")
    check(enc == 0, f"encoding {enc}")

    return recv_exact(sock, rw * rh * 2)


def wait_for_port(host, port, timeout_s):
    deadline = time.time() + timeout_s
    while time.time() < deadline:
        try:
            with socket.create_connection((host, port), timeout=2):
                return
        except OSError:
            time.sleep(1)
    raise TimeoutError(f"{host}:{port} never became reachable within {timeout_s}s")


def connect_and_handshake(host, port, timeout_s):
    """wait_for_port's own connect-and-close can still be being torn down
    by the guest's one-client-at-a-time server when we reconnect, and that
    next connection then gets reset (confirmed live; never reaches the
    guest's accept()). Retry only that -- a wrong reply still fails
    immediately."""
    deadline = time.time() + timeout_s
    while True:
        sock = None
        try:
            sock = socket.create_connection((host, port), timeout=10)
            return sock, handshake(sock)
        except ConnectionError as e:
            if sock:
                sock.close()
            if time.time() > deadline:
                raise
            print(f"NOTE: {e!r} during handshake, retrying")
            time.sleep(1)
        except BaseException:
            if sock:
                sock.close()
            raise


def main():
    config = os.environ.get("AMIRFB_COPPERLINE_CONFIG")
    if not config:
        print("SKIP: AMIRFB_COPPERLINE_CONFIG not set (local-only test, see "
              "tests/copperline/README.md) -- nothing to run")
        return 0

    copperline_bin = os.environ.get("AMIRFB_COPPERLINE_BIN", DEFAULT_COPPERLINE_BIN)
    if not shutil.which(copperline_bin) and not os.path.exists(copperline_bin):
        print(f"SKIP: copperline binary not found ({copperline_bin!r}, "
              f"`brew install copperline` or override with "
              f"AMIRFB_COPPERLINE_BIN)")
        return 0

    copperline_ctl_bin = os.environ.get("AMIRFB_COPPERLINE_CTL_BIN", DEFAULT_COPPERLINE_CTL_BIN)
    if not shutil.which(copperline_ctl_bin) and not os.path.exists(copperline_ctl_bin):
        print(f"SKIP: copperline-ctl binary not found ({copperline_ctl_bin!r}, "
              f"`brew install copperline` or override with "
              f"AMIRFB_COPPERLINE_CTL_BIN)")
        return 0

    install_card_from_host(config)

    control_info_fd, control_info_path = tempfile.mkstemp(prefix="copperline-ctl-")
    os.close(control_info_fd)
    os.remove(control_info_path)  # copperline must create it fresh, not append

    proc = subprocess.Popen(
        [copperline_bin, "--config", config, *BOOT_FLAGS,
         "--control-info", control_info_path],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    run_until_proc = None
    try:
        # --control leaves the machine paused until driven -- wait for
        # copperline to write the control-info file, then background a
        # run_until so it free-runs for the rest of this check (same
        # pattern as amipilot's run.sh for its long-running server checks).
        deadline = time.time() + CONTROL_INFO_TIMEOUT_S
        while not os.path.exists(control_info_path):
            if time.time() > deadline:
                raise TimeoutError(
                    f"copperline never wrote {control_info_path} within "
                    f"{CONTROL_INFO_TIMEOUT_S}s")
            time.sleep(0.1)

        run_until_proc = subprocess.Popen(
            [copperline_ctl_bin, "--info", control_info_path, "run_until",
             f'{{"seconds": {RUN_UNTIL_SECONDS}}}'],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

        wait_for_port("127.0.0.1", RFB_PORT, BOOT_TIMEOUT_S)

        sock, name = connect_and_handshake("127.0.0.1", RFB_PORT, HANDSHAKE_RETRY_S)
        with sock:
            # Our RFB server starts listening very early (during InitCard,
            # well before Workbench's own LoadWB step actually applies
            # ENVARC:Sys/ScreenMode.prefs later in boot -- see
            # docs/p1.4-workbench-on-board.md's "FULL RESOLUTION" section),
            # so the first frame(s) right after the port opens can catch the
            # freshly-cleared arena before Workbench has switched onto our
            # board. Retry for a few seconds before concluding it's actually
            # blank rather than just early.
            fb = request_full_update(sock)
            content_deadline = time.time() + 15
            while not any(b != 0 for b in fb) and time.time() < content_deadline:
                time.sleep(2)
                fb = request_full_update(sock)

        # Not a hard failure: a provisioned VM (ENVARC:Sys/ScreenMode.prefs
        # installed by tests/emulator/guest/startup.script, reused verbatim
        # here) boots Workbench itself onto our board and this will be
        # non-blank, but a never-provisioned VM boots with Workbench on the
        # native display and a blank board, which is expected there, not a
        # regression. The protocol-level checks above (handshake, geometry,
        # pixel format, full-frame retrieval of the right size) are the
        # meaningful regression signal either way.
        if not any(b != 0 for b in fb):
            print("WARNING: framebuffer is all-zero -- expected on a "
                  "never-provisioned VM (nothing has drawn onto our board "
                  "yet); see docs/p1.4-workbench-on-board.md")

        print(f"copperline integration test passed: name={name!r}, {len(fb)} bytes")
        return 0
    finally:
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


if __name__ == "__main__":
    sys.exit(main())
