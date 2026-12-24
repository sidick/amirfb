#!/usr/bin/env python3
"""volamos-hosted RFB server test.

Runs the real m68k RFB server task (src/amiga/rfb_server.c, built into
tests/volamos/server_harness.c) under volamos with `--net=loopback`, then
drives it from the host with tools/rfb_client.py. No emulator, Kickstart or
Picasso96 needed -- see tests/volamos/README.md for what this does and
doesn't cover.

Usage: run_volamos_test.py <server_harness> [volamos-binary]
Runs once with an R5G6B5 screen and once with an 8-bit CLUT one.
Exits 77 (skipped) if volamos isn't available.
"""
import os
import shutil
import socket
import subprocess
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "tools"))
import rfb_client  # noqa: E402

W, H = 320, 200
# Must match server_harness.c.
REGION_A = (16, 32)
REGION_B = (192, 96)
REGION_W, REGION_H = 64, 32
COLOURS_A = (0xF800, 0x07E0)
COLOURS_B = (0x001F, 0xFFFF)


def rgb565(p565):
    return (((p565 >> 11) & 31) * 255 // 31,
            ((p565 >> 5) & 63) * 255 // 63,
            (p565 & 31) * 255 // 31)


def clut_rgb(blue):
    """server_harness.c's harness_palette(blue)."""
    return lambda v: (v & 0xFF, 255 - (v & 0xFF), blue)


# Native pixel value -> expected colour, for the screen being tested.
rgb = rgb565


def pattern(x, y):
    return rgb(((x * 257) ^ (y * 131)) & 0xFFFF)


def pixel(img, x, y):
    o = (y * W + x) * 3
    return tuple(img[o:o + 3])


def region_state(img, origin, colours):
    """'pattern', 0, 1 or 'mixed' for one mutating region. Compared as a
    whole: on a CLUT screen single pattern pixels can equal a fill colour."""
    rx, ry = origin
    coords = [(x, y) for y in range(ry, ry + REGION_H)
              for x in range(rx, rx + REGION_W)]
    seen = [pixel(img, x, y) for x, y in coords]
    for state in (0, 1):
        if all(p == rgb(colours[state]) for p in seen):
            return state
    if seen == [pattern(x, y) for x, y in coords]:
        return "pattern"
    return "mixed"


def stray_pixels(img):
    bad = 0
    for y in range(H):
        for x in range(W):
            in_a = (REGION_A[0] <= x < REGION_A[0] + REGION_W and
                    REGION_A[1] <= y < REGION_A[1] + REGION_H)
            in_b = (REGION_B[0] <= x < REGION_B[0] + REGION_W and
                    REGION_B[1] <= y < REGION_B[1] + REGION_H)
            if not (in_a or in_b) and pixel(img, x, y) != pattern(x, y):
                bad += 1
    return bad


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def connect_when_up(port, proc, timeout=30):
    """Session() retried until the guest's listener is accepting. The
    server serves one client at a time, so no separate readiness probe
    connection is made."""
    deadline = time.time() + timeout
    while time.time() < deadline:
        if proc.poll() is not None:
            return None
        try:
            return rfb_client.Session(host="127.0.0.1", port=port, encodings=(
                rfb_client.ENC_COPYRECT, rfb_client.ENC_RRE,
                rfb_client.ENC_HEXTILE, rfb_client.ENC_RAW))
        except OSError:
            time.sleep(0.3)
    return None


def run(volamos, harness, clut):
    global rgb
    rgb = clut_rgb(0) if clut else rgb565
    print("8-bit CLUT screen:" if clut else "R5G6B5 screen:")

    port = free_port()
    proc = subprocess.Popen(
        [volamos, "--cpu", "68020", "--net=loopback", harness, str(port)]
        + (["clut"] if clut else []),
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    failures = []
    try:
        s = connect_when_up(port, proc)
        if s is None:
            print("FAIL: could not connect to the guest's RFB listener")
            failures.append("no connection")
        else:
            if (s.width, s.height) != (W, H):
                failures.append(f"ServerInit size {s.width}x{s.height}, want {W}x{H}")
            if s.name != b"AmiRFB":
                failures.append(f"desktop name {s.name!r}")

            # 1. Baseline: one full non-incremental frame, pixel-exact.
            s.request_update(incremental=False)
            baseline = s.read_update()
            mism = sum(1 for y in range(H) for x in range(W)
                       if pixel(s.img, x, y) != pattern(x, y))
            print(f"baseline frame: {mism} mismatched pixels")
            if mism:
                failures.append(f"baseline frame has {mism} mismatched pixels")

            if any(r["kind"] != "hextile" for r in baseline):
                failures.append(f"baseline not sent as Hextile: {baseline}")
            if clut:
                rgb = clut_rgb(255)  # the mutator switches palette next

            # 2. Both mutating regions must arrive through incremental
            # updates: A via the hook (dirty-queue) path, B via the
            # tile-hash scan only. The fill and blit that are undone at
            # once (regions C and D) must leave no trace, however the
            # server chose to send them.
            deadline = time.time() + 30
            states = {"A": None, "B": None}
            kinds = set()
            stray = None
            corner_resent = 0
            while time.time() < deadline:
                s.sock.settimeout(5)
                s.request_update(incremental=True)
                try:
                    rects = s.read_update()
                except socket.timeout:
                    continue
                kinds.update(r["kind"] for r in rects)
                corner_resent += any(r["x"] == 0 and r["y"] == 0 for r in rects)
                states["A"] = region_state(s.img, REGION_A, COLOURS_A)
                states["B"] = region_state(s.img, REGION_B, COLOURS_B)
                if (states["A"] in (0, 1) and states["B"] in (0, 1) and
                        kinds >= {"copyrect", "rre", "hextile"}):
                    stray = stray_pixels(s.img)
                    if not stray:
                        break
            print(f"after incremental updates: region A={states['A']} "
                  f"(hook path), region B={states['B']} (tile-hash path)")
            for name in ("A", "B"):
                if states[name] not in (0, 1):
                    failures.append(f"region {name} never updated cleanly "
                                    f"(last state {states[name]!r})")
            print(f"encodings used: {', '.join(sorted(kinds))}; "
                  f"{stray} stale pixels outside the regions")
            if stray:
                failures.append(f"{stray} pixels outside the regions changed")
            for kind in ("copyrect", "rre", "hextile"):
                if kind not in kinds:
                    failures.append(f"no {kind} rect was sent")
            # Nothing ever draws in the top-left tile, so only the palette
            # change may send it again.
            if corner_resent > (1 if clut else 0):
                failures.append(f"unchanged corner sent {corner_resent} times")
            s.close()
    finally:
        proc.terminate()
        try:
            out, _ = proc.communicate(timeout=10)
        except subprocess.TimeoutExpired:
            proc.kill()
            out, _ = proc.communicate()
        if failures:
            print("--- guest output ---")
            print(out)

    if failures:
        for f in failures:
            print("FAIL:", f)
        return 1
    print("PASS")
    return 0


def main():
    harness = sys.argv[1]
    volamos = sys.argv[2] if len(sys.argv) > 2 else shutil.which("volamos")
    if not volamos:
        print("SKIP: volamos not found")
        return 77
    return run(volamos, harness, clut=False) | run(volamos, harness, clut=True)


if __name__ == "__main__":
    sys.exit(main())
