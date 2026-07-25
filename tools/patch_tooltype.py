#!/usr/bin/env python3
"""Patch one ToolType string in a classic AmigaOS .info (DiskObject) file.

The on-disk ToolTypes block is a sequential array of (4-byte big-endian
length, NUL-terminated string) entries -- length includes the terminator.
Replacing one entry with a same- or different-length string only requires
rewriting that entry's length prefix and bytes; every later byte in the
file just shifts, which is safe because nothing else in the format
references absolute offsets into this block.

Usage: patch_tooltype.py <icon.info> <old=value> <new=value>
"""
import sys


def patch(path, old, new):
    data = bytearray(open(path, "rb").read())
    old_bytes = old.encode("ascii") + b"\x00"
    idx = data.find(old_bytes)
    if idx < 0:
        raise SystemExit(f"tooltype {old!r} not found in {path}")
    prefix_off = idx - 4
    old_len = int.from_bytes(data[prefix_off:idx], "big")
    if old_len != len(old_bytes):
        raise SystemExit(
            f"length prefix {old_len} != {len(old_bytes)}; not a tooltype entry?"
        )
    new_bytes = new.encode("ascii") + b"\x00"
    new_prefix = len(new_bytes).to_bytes(4, "big")
    data[prefix_off:idx + len(old_bytes)] = new_prefix + new_bytes
    open(path, "wb").write(data)
    print(f"{path}: {old!r} -> {new!r}")


if __name__ == "__main__":
    if len(sys.argv) != 4:
        raise SystemExit(__doc__)
    patch(sys.argv[1], sys.argv[2], sys.argv[3])
