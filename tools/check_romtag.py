#!/usr/bin/env python3
"""Fail the build if a card has no library ROMTag for exec to find.

Nothing in the C source references the ROMTag, so a compiler is free to
discard it (GCC 16 did), and the result still links cleanly -- it just
never loads. Run by `make card`.

Usage: check_romtag.py <amirfb.card>
"""
import struct
import sys

RTC_MATCHWORD = b"\x4a\xfc"
RTF_AUTOINIT = 0x80
NT_LIBRARY = 9
HUNK_CODE, HUNK_DATA = 0x3E9, 0x3EA


def has_romtag(d):
    p = d.find(RTC_MATCHWORD)
    while p >= 0:
        if p + 26 <= len(d):
            # rt_MatchTag points back at the tag itself; before relocation
            # that is its offset within the hunk, which must therefore start
            # (type longword, size longword, contents) that far back.
            hunk = p - struct.unpack_from(">I", d, p + 2)[0] - 8
            if (hunk >= 0
                    and struct.unpack_from(">I", d, hunk)[0] & 0x3FFFFFFF
                    in (HUNK_CODE, HUNK_DATA)
                    and d[p + 10] & RTF_AUTOINIT and d[p + 12] == NT_LIBRARY):
                return True
        p = d.find(RTC_MATCHWORD, p + 1)
    return False


def main():
    path = sys.argv[1]
    with open(path, "rb") as f:
        if not has_romtag(f.read()):
            print(f"ERROR: {path} has no library ROMTag -- it would never "
                  f"load", file=sys.stderr)
            return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
