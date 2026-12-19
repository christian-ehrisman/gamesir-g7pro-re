#!/usr/bin/env python3
"""Minimal JieLi .ufw/.fw container inspector/extractor (port of opensir ufw.rs)."""
from __future__ import annotations
import struct
import sys
from pathlib import Path

HEADER_LEN = 0x40
ENTRY_LEN = 0x50
FLASH_TYPES = {0x00, 0x20, 0x21, 0x22, 0x23, 0x24}
ISD_CONFIG_TYPE = 0x34
ENC_DEFAULT_KEY = 0xFFFF
KNOWN_KEY_GROUPS = [0xFFFF, 0x4317, 0x86E1]
POLY = 0x1021
TOP_BIT = 0x8000
SFC_BLOCK = 32
ISD_PLAIN_HEAD = b"#" * 32


def crc16_xmodem(data: bytes) -> int:
    crc = 0
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ POLY) & 0xFFFF if (crc & TOP_BIT) else (crc << 1) & 0xFFFF
    return crc


def jl_enc(data: bytes, key: int) -> bytes:
    state = key
    out = bytearray(len(data))
    for i, b in enumerate(data):
        out[i] = b ^ (state & 0xFF)
        state = (((state << 1) ^ POLY) & 0xFFFF) if (state & TOP_BIT) else ((state << 1) & 0xFFFF)
    return bytes(out)


def jl_sfc(data: bytes, key: int, base: int) -> bytes:
    out = bytearray()
    for at in range(0, len(data), SFC_BLOCK):
        block_key = (key ^ (((base + at) >> 2) & 0xFFFF)) & 0xFFFF
        out.extend(jl_enc(data[at:at + SFC_BLOCK], block_key))
    return bytes(out)


def u16(data, at):
    return struct.unpack_from("<H", data, at)[0]


def u32(data, at):
    return struct.unpack_from("<I", data, at)[0]


def ascii_name(raw: bytes):
    return raw.split(b"\0", 1)[0].decode("latin1", "replace")


class Ufw:
    def __init__(self, data: bytes, hdr_key: int = ENC_DEFAULT_KEY):
        self.data = data
        self.hdr_key = hdr_key
        head = jl_enc(data[:HEADER_LEN], hdr_key)
        self.hdr_crc = u16(head, 0)
        self.list_crc = u16(head, 2)
        self.size = u32(head, 4)
        self.count = u16(head, 8)
        self.f0a = u16(head, 10)
        self.f0c = u32(head, 12)
        self.chip = ascii_name(head[0x10:HEADER_LEN])
        self.hdr_ok = crc16_xmodem(head[2:]) == self.hdr_crc
        table = data[HEADER_LEN:HEADER_LEN + self.count * ENTRY_LEN]
        self.list_ok = len(table) == self.count * ENTRY_LEN and crc16_xmodem(table) == self.list_crc
        self.entries = []
        for i in range(self.count):
            chunk = table[i * ENTRY_LEN:(i + 1) * ENTRY_LEN]
            if len(chunk) < ENTRY_LEN:
                break
            plain = jl_enc(chunk, hdr_key)
            self.entries.append({
                "kind": u16(plain, 0), "index": u16(plain, 2), "crc": u16(plain, 4),
                "offset": u32(plain, 8), "size": u32(plain, 12), "padded": u32(plain, 16),
                "name": ascii_name(plain[0x40:ENTRY_LEN]),
            })
        self.chipkey = self._find_chipkey()
        for e in self.entries:
            raw = data[e["offset"]:e["offset"] + e["size"]]
            e["crc_ok"] = crc16_xmodem(self.plain(e)) == e["crc"]

    def _find_chipkey(self):
        cfg = next((e for e in self.entries if e["kind"] == ISD_CONFIG_TYPE), None)
        if not cfg:
            return None
        raw = self.data[cfg["offset"]:cfg["offset"] + SFC_BLOCK]
        if len(raw) < SFC_BLOCK:
            return None
        shift = (cfg["offset"] >> 2) & 0xFFFF
        for k in KNOWN_KEY_GROUPS:
            if jl_enc(raw, k ^ shift) == ISD_PLAIN_HEAD:
                return k
        for k in range(0x10000):
            if jl_enc(raw, k ^ shift) == ISD_PLAIN_HEAD:
                return k
        return None

    def plain(self, e):
        raw = self.data[e["offset"]:e["offset"] + e["size"]]
        if e["kind"] in FLASH_TYPES:
            return raw
        if self.chipkey is not None:
            return jl_sfc(raw, self.chipkey, e["offset"])
        return raw

    def extract(self, out_dir: Path):
        out_dir.mkdir(parents=True, exist_ok=True)
        written = []
        for i, e in enumerate(self.entries):
            name = e["name"].split("/")[-1] or "unnamed"
            dest = out_dir / f"{i:02d}_{name}"
            dest.write_bytes(self.plain(e))
            written.append(dest)
        return written


def inspect(path, extract_dir=None):
    data = Path(path).read_bytes()
    u = Ufw(data)
    print(f"== {path}")
    print(f"size={len(data)} hdr_key=0x{u.hdr_key:04X} chip={u.chip!r} chipkey={('0x%04X' % u.chipkey) if u.chipkey is not None else None} "
          f"declared={u.size} count={u.count} hdr_ok={u.hdr_ok} list_ok={u.list_ok}")
    for e in u.entries:
        print(f"  kind=0x{e['kind']:02x} idx={e['index']} off=0x{e['offset']:06x} size={e['size']:>8} padded={e['padded']:>8} crc_ok={e['crc_ok']} name={e['name']!r}")
    if extract_dir:
        for p in u.extract(Path(extract_dir)):
            print("  wrote", p, p.stat().st_size)
    return u


if __name__ == "__main__":
    for a in sys.argv[1:]:
        if "@" in a:
            path, ext = a.split("@", 1)
            inspect(path, ext)
        else:
            inspect(a)
