#!/usr/bin/env python3
"""Carve embedded .ufw / .json resources out of HJC.GameSir.Nexus2_0.dll.

Port of the clean-room algorithm from idiazraz/opensir (nexus.rs), originally
credited to xsyetopz/gamesir-fw. Input DLL is supplied by the user (extracted
from their own installed Microsoft Store GameSir Nexus package).
"""
import json
import sys
from pathlib import Path

PREFIX = b"HJC.GameSir.Nexus2_0."


def find_subslice(haystack, needle, start=0):
    return haystack.find(needle, start)


def window(data, at, length):
    s = min(at, len(data))
    e = min(s + length, len(data))
    return data[s:e]


def varint(data, at):
    def byte(n):
        if at + n >= len(data):
            raise ValueError("resource table truncated")
        return data[at + n]
    x = byte(0)
    if x & 1 == 0:
        return x >> 1, at + 1
    if x & 3 == 1:
        return (x >> 2) | (byte(1) << 6), at + 2
    if x & 7 == 3:
        return (x >> 3) | (byte(1) << 5) | (byte(2) << 13), at + 3
    if x & 15 == 7:
        return (x >> 4) | (byte(1) << 4) | (byte(2) << 12) | (byte(3) << 20), at + 4
    return int.from_bytes(window(data, at + 1, 4), "little"), at + 5


def name_end(data, start):
    end = start + len(PREFIX)
    while True:
        if end >= len(data):
            return None
        b = data[end]
        if not ((0x21 <= b <= 0x7E) or b == 0x20):
            return None
        rest = data[end:]
        if rest.startswith(b".ufw"):
            return end + 4
        if rest.startswith(b".json"):
            return end + 5
        end += 1


def carve(dll_path, out_dir):
    data = Path(dll_path).read_bytes()
    entries = []
    pos = 0
    while True:
        at = find_subslice(data, PREFIX, pos)
        if at < 0:
            break
        end = name_end(data, at)
        if end is None:
            pos = at + 1
            continue
        offset, nxt = varint(data, end)
        length, _ = varint(data, nxt)
        name = data[at + len(PREFIX):end].decode("utf-8", "replace")
        entries.append((name, offset, length))
        pos = end
    if not entries:
        raise SystemExit("no resource entries found")
    first = min(entries, key=lambda e: e[1])
    # The first resource is the JSON device list; find the printable JSON run
    # that parses at exactly that length. A regex scan over printable runs is
    # fast (the naive per-bracket json.loads loop takes minutes on a 78 MB DLL).
    import re
    base = None
    for m in re.finditer(rb"[\x09\x0a\x0d\x20-\x7e]{100,}", data):
        s = m.group()
        if s[:1] not in (b"[", b"{"):
            continue
        try:
            json.loads(window(data, m.start(), first[2]))
            base = m.start()
            break
        except Exception:
            continue
    if base is None:
        raise SystemExit("blob base not found")
    out_dir = Path(out_dir)
    written = []
    for name, offset, length in entries:
        parts = name.split(".")
        path = out_dir.joinpath(*parts[:-1], f"{parts[-2]}.{parts[-1]}" if len(parts) > 1 else name)
        path.parent.mkdir(parents=True, exist_ok=True)
        body = window(data, base + offset, length)
        path.write_bytes(body)
        written.append((length, str(path)))
    return sorted(written, reverse=True)


if __name__ == "__main__":
    dll = sys.argv[1] if len(sys.argv) > 1 else "binaries/g7pro-official/nexus-2.6.7/HJC.GameSir.Nexus2_0.dll"
    out = sys.argv[2] if len(sys.argv) > 2 else "binaries/g7pro-official/nexus-2.6.7/carved"
    res = carve(dll, out)
    for length, path in res:
        print(f"{length:>9}  {path}")
    print(f"total {len(res)} resources")
