#!/usr/bin/env python3
"""Build a minimal Picasso96Settings (FORM P96S) file for issue #44 (ship
a working Devs:Picasso96Settings for end users). Format verified
byte-for-byte against a real Picasso96Mode-written file
(docs/p1.2-mode-registration-findings.md).

board_type/RSHD active/MIHD timing defaults below are taken directly from
a real, shipped installer file -- MNT Research's ZZ9000/VA2000 driver
archives (ZZ9000Installer1_6.lha, Devs/Picasso96Settings) both ship a
STATIC settings block (not GUI-generated at install time) under the
BT_uaegfx (14) masquerade, with their own product name as BDNM (not
literally "uaegfx") -- direct real-world precedent for exactly our
situation (an unregistered/masqueraded BoardType needing a working
settings file). RSHD active=1/last_selected=2 and MIHD OpenCount=0/
Active=1 come from that same file; the previous version of this tool had
active=-1 which no real captured file uses.

Usage: make_settings.py <output-path> [board-name]
"""
import struct
import sys


def chunk_exact(tag, body, real_len):
    """IFF chunk with a possibly-odd real body length (size field uses the
    unpadded length; the pad byte is appended but not counted)."""
    padded = body if real_len % 2 == 0 else body + b"\x00"
    return tag.encode("ascii") + struct.pack(">I", real_len) + padded


def sthd(board_type, local_ordering, last_selected, name_field):
    name = name_field.encode("ascii")[:29].ljust(30, b"\x00")
    body = struct.pack(">IHh", board_type, local_ordering, last_selected) + name
    assert len(body) == 38
    return chunk_exact("STHD", body, 38)


def bdnm(name):
    # BOARDNAMEMAXCHARS=30, +NUL, even-padded -> 32 observed.
    body = name.encode("ascii")[:31] + b"\x00"
    if len(body) % 2:
        body += b"\x00"
    return chunk_exact("BDNM", body, len(body))


def rshd(display_id, width, height, active, last_selected, flags, name):
    nm = name.encode("ascii")[:21].ljust(22, b"\x00")
    body = struct.pack(">IHHhhH", display_id, width, height, active,
                       last_selected, flags) + nm
    assert len(body) == 36
    return chunk_exact("RSHD", body, 36)


def mihd(width, height, depth, flags, hor_total, hor_blank, hor_sync_start,
         hor_sync_size, ver_total, ver_blank, ver_sync_start, ver_sync_size,
         pixel_clock, pll1=0, pll2=0):
    body = struct.pack(
        ">hhHHBBHHHHBBHHHHBBI",
        0, 1,                            # OpenCount, Active (real captured files: 1, not -1)
        width, height, depth, flags,
        hor_total, hor_blank, hor_sync_start, hor_sync_size, 0, 0,
        ver_total, ver_blank, ver_sync_start, ver_sync_size, pll1, pll2,
        pixel_clock,
    )
    assert len(body) == 34, len(body)
    return chunk_exact("MIHD", body, 34)


def anno(text):
    body = ("\0" + text + "\0").encode("ascii")
    if len(body) % 2:
        body += b"\x00"
    return chunk_exact("ANNO", body, len(body))


# One entry per src/card/amirfb_card.c's g_modes[] -- keep the two in
# sync by hand (issue #44 decoupled them: the driver no longer builds its
# own bi->ResolutionsList entries, so nothing enforces this automatically
# any more). DisplayID bases match the ones AmirfbRegisterResolution()
# used to register directly (0x6000_1000/0x6010_1000/0x6020_1000, unused
# since issue #44 removed that code, so safe to reuse here) -- keeping
# them means tools/screenmode-amirfb-800x600-16bit.prefs' already-saved
# DisplayID (0x60001102) still resolves to the same mode. CRTC placeholder
# shape (HorTotal/VerTotal = dimension+8, trivial 2-pixel sync, no real
# blanking) matches the driver's own former registration-time values,
# proven live over months of P1-P3 testing; PixelClock reuses
# AMIRFB_MODE_PIXELCLOCK's exact formula (width*height*60) so this file
# and the live ResolvePixelClock/GetPixelClock vectors never disagree
# (issue #51 was exactly that kind of drift). flags=0x18 (GMF_HPOLARITY|
# GMF_VPOLARITY going by real captured files' bit pattern) is confirmed
# live (issue #44) to render correctly, not a guess.
#
# depths (issue #11 follow-up, per Simon: higher-res 8-bit screens for
# speed): every resolution ships BOTH an 8-bit CLUT and a 16-bit MIHD
# under its one RSHD -- the multi-depth-per-resolution layout real
# Picasso96Mode-written files use; ScreenMode Prefs then exposes the
# depth via its Colors slider rather than as separate list entries.
# 960x540 is quarter-1080p (Simon's suggestion): unusual on its own,
# but scales cleanly 2x to 1920x1080 in any client-side scaler.
# Keep in sync with src/card/amirfb_card.c's g_modes[] by hand, and
# keep every (width * depth-bytes) stride distinct across the whole
# table -- amirfb_capture_active_geometry identifies the active mode
# from render-op stride alone.
MODES = (
    # (width, height, depths, display_id)
    (800, 600, (8, 16), 0x60001000),
    (640, 480, (8, 16), 0x60101000),
    (1024, 768, (8, 16), 0x60201000),
    (960, 540, (8, 16), 0x60301000),
    # issue #58 (SetGC-primary capture) made stride collisions legal,
    # unblocking these: 720p, plus the native-geometry twins from issue
    # #19's design note (PAL ilace/PAL, NTSC ilace/NTSC hires) -- all
    # >= Workbench's 640x200 minimum, so usable as desktop modes today.
    (1280, 720, (8, 16), 0x60401000),
    (640, 512, (8, 16), 0x60501000),
    (640, 256, (8, 16), 0x60601000),
    (640, 400, (8, 16), 0x60701000),
    (640, 200, (8, 16), 0x60801000),
)


def build(board_name, monitor_name="AmiRFB", board_type=14):
    """board_type defaults to 14 (BT_uaegfx) -- our own bi->BoardType
    masquerade (issue #28), matching what ZZ9000/VA2000 actually ship."""
    body = b"P96S"
    body += anno("$VER: amirfb make_settings.py 0.3")
    body += sthd(board_type=board_type, local_ordering=0, last_selected=1,
                name_field=monitor_name)
    body += bdnm(board_name)

    for width, height, depths, display_id in MODES:
        body += rshd(display_id=display_id, width=width, height=height,
                    active=1, last_selected=2, flags=0x0002,
                    name=f"{board_name}:{width}x{height}")
        for depth in depths:
            body += mihd(width=width, height=height, depth=depth, flags=0x18,
                        hor_total=width + 8, hor_blank=0, hor_sync_start=2,
                        hor_sync_size=2, ver_total=height + 8, ver_blank=0,
                        ver_sync_start=2, ver_sync_size=2,
                        pixel_clock=width * height * 60, pll1=0, pll2=1)

    return b"FORM" + struct.pack(">I", len(body)) + body


if __name__ == "__main__":
    if len(sys.argv) < 2:
        raise SystemExit(__doc__)
    out_path = sys.argv[1]
    # board_name is only the DISPLAYED board/mode name (BDNM + the
    # "<name>:800x600" RSHD strings ScreenMode shows) -- NOT the
    # masquerade, which is board_type=14 (BT_uaegfx) in build(). So it can
    # be our own brand rather than "uaegfx": P96 matches the settings file
    # to the board by type, not name (the driver's own bi->BoardName is
    # "amirfb.card" and already differs). Same freedom MNT uses shipping
    # BT_uaegfx boards named "ZZ9000".
    board_name = sys.argv[2] if len(sys.argv) > 2 else "AmiRFB"
    data = build(board_name)
    with open(out_path, "wb") as f:
        f.write(data)
    print(f"wrote {out_path}: {len(data)} bytes, board={board_name!r}")
