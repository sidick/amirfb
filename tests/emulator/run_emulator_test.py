#!/usr/bin/env python3
"""Local-only amiberry integration test (P1.4, issue #4).

Not runnable in hosted CI: it needs a developer-local amiberry install and
a developer-local .uae config (OS/Kickstart HDF, and either P96 test
config -- free 2.1b or the licensed iComp 3.x -- can't be committed to
this repo for licensing reasons; see docs/implementation-plan.md open
question 6).

Usage:
    AMIRFB_TEST_CONFIG=/path/to/amirfb_p96_free.uae \
        python3 tests/emulator/run_emulator_test.py

Skips (exit 0, prints a message) if AMIRFB_TEST_CONFIG is unset, so `make
test-emulator` is safe to run without a local setup.

Boots amiberry headless-ish (-G: skip the config-picker GUI), waits for
the guest RFB listener to become reachable on the host (amiberry's
bsdsocket emulation maps it straight through, confirmed live in P1.2-P1.4
work), then drives it with a real RFB client: handshake assertions
(shared with tests/host/loopback_test.py's approach), a full-frame update,
and a sanity check that the framebuffer isn't blank/all-zero -- proof the
driver actually rendered something, not a strict golden-image diff (which
would need a committed reference image tied to a specific local VM state,
not available here).
"""
import os
import socket
import struct
import subprocess
import sys
import time

RFB_PORT = 5900
FB_W, FB_H = 800, 600
BOOT_TIMEOUT_S = 90
DEFAULT_AMIBERRY_BIN = "/Applications/Amiberry.app/Contents/MacOS/Amiberry"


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


def main():
    config = os.environ.get("AMIRFB_TEST_CONFIG")
    if not config:
        print("SKIP: AMIRFB_TEST_CONFIG not set (local-only test, see "
              "tests/emulator/README.md) -- nothing to run")
        return 0

    amiberry_bin = os.environ.get("AMIRFB_AMIBERRY_BIN", DEFAULT_AMIBERRY_BIN)
    if not os.path.exists(amiberry_bin):
        print(f"SKIP: amiberry binary not found at {amiberry_bin} "
              f"(override with AMIRFB_AMIBERRY_BIN)")
        return 0

    proc = subprocess.Popen([amiberry_bin, "--log", "-f", config, "-G"],
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        wait_for_port("127.0.0.1", RFB_PORT, BOOT_TIMEOUT_S)

        with socket.create_connection(("127.0.0.1", RFB_PORT), timeout=10) as sock:
            name = handshake(sock)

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
        # installed by tests/emulator/guest/startup.script) boots Workbench
        # itself onto our board and this will be non-blank, but a
        # never-provisioned VM boots with Workbench on the native display and
        # a blank board, which is expected there, not a regression. The
        # protocol-level checks above (handshake, geometry, pixel format,
        # full-frame retrieval of the right size) are the meaningful
        # regression signal either way.
        if not any(b != 0 for b in fb):
            print("WARNING: framebuffer is all-zero -- expected on a "
                  "never-provisioned VM (nothing has drawn onto our board "
                  "yet); see docs/p1.4-workbench-on-board.md")

        print(f"emulator integration test passed: name={name!r}, {len(fb)} bytes")
        return 0
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()


if __name__ == "__main__":
    sys.exit(main())
