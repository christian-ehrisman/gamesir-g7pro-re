#!/usr/bin/env python3
"""Locate and dump HID report descriptors in a firmware blob (usage-page-first starts)."""
import sys
from pathlib import Path

STARTS = [b"\x05\x01\x09", b"\x05\x0c\x09", b"\x05\x08\x09", b"\x06\x00\xff\x09", b"\x06\xf0\xff\x09"]


def item_len(d, i):
    b = d[i]
    if b == 0xFE:
        return 3 + d[i + 1]
    n = b & 3
    return 1 + (4 if n == 3 else n)


def parse_from(d, s, maxlen=2048):
    i = s
    depth = 0
    started = False
    collections = 0
    has_input = False
    has_output = False
    while i < len(d) and i - s < maxlen:
        b = d[i]
        n = item_len(d, i)
        if n <= 0 or i + n > len(d):
            return None
        if b in (0xA0, 0xA1):  # Collection
            depth += 1
            started = True
            collections += 1
        elif b == 0xC0:  # End Collection
            depth -= 1
            if depth < 0:
                return None
            if started and depth == 0:
                end = i + n
                if has_input and collections >= 1:
                    return end - s, d[s:end], collections, has_input, has_output
                return None
        elif b == 0x81:
            has_input = True
        elif b == 0x91:
            has_output = True
        i += n
    return None


def scan(data):
    found = []
    starts = []
    for pat in STARTS:
        pos = 0
        while True:
            i = data.find(pat, pos)
            if i < 0:
                break
            starts.append(i)
            pos = i + 1
    for s in sorted(set(starts)):
        r = parse_from(data, s)
        if r and r[0] >= 20:
            n, d, cols, hi, ho = r
            found.append((s, n, d, cols, hi, ho))
    return found


if __name__ == "__main__":
    data = Path(sys.argv[1]).read_bytes()
    for s, n, d, cols, hi, ho in scan(data):
        # signature: usage pages / report ids
        text = d.hex()
        print(f"0x{s:06x} len={n:4d} cols={cols:2d} in={hi} out={ho}  {d[:40].hex(' ')}")
        if len(sys.argv) > 2 and sys.argv[2] == "--full":
            print(d.hex(" "))
