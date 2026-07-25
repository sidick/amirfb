#!/usr/bin/env python3
"""Build a minimal Picasso96Settings (FORM P96S) file for testing whether
an explicit resolution entry gets amirfb an 800x600 mode registered
(docs/p1.2-mode-registration-findings.md). Format per
~/src/p96-experiment/docs/picasso96-settings-format.md, verified
byte-for-byte against a real Picasso96Mode-written file.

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
        0, -1,                           # OpenCount, Active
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


def build(board_name, monitor_name="amirfb-test"):
    body = b"P96S"
    body += anno("$VER: amirfb make_settings.py 0.1")
    body += sthd(board_type=0, local_ordering=0, last_selected=0,
                name_field=monitor_name)
    body += bdnm(board_name)

    # One resolution: 800x600, depth 16 only (our only declared format).
    # Timing: textbook VESA-ish 800x600@60 in pixels/lines; GMF_DOUBLESCAN|
    # HPOLARITY|VPOLARITY (0x1C) and the pixel clock reused from a known-
    # good captured UAE 800x600 record (picasso96-settings-format.md).
    body += rshd(display_id=0x50021000, width=800, height=600,
                active=-1, last_selected=0, flags=0x0002,
                name=f"{board_name}:800x600")
    body += mihd(width=800, height=600, depth=16, flags=0x1C,
                hor_total=1056, hor_blank=256, hor_sync_start=840,
                hor_sync_size=128, ver_total=628, ver_blank=28,
                ver_sync_start=601, ver_sync_size=4,
                pixel_clock=32005343)

    return b"FORM" + struct.pack(">I", len(body)) + body


if __name__ == "__main__":
    if len(sys.argv) < 2:
        raise SystemExit(__doc__)
    out_path = sys.argv[1]
    board_name = sys.argv[2] if len(sys.argv) > 2 else "amirfb.card"
    data = build(board_name)
    with open(out_path, "wb") as f:
        f.write(data)
    print(f"wrote {out_path}: {len(data)} bytes, board={board_name!r}")
