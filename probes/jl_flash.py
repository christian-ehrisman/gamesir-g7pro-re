#!/usr/bin/env python3
"""Unpack a JieLi AC695X flash image into app.bin / cfg_tool.bin / decrypted.bin.

Adapted from muhchaudhary/c2-open-firmware `fw-re/jl.py` + `fw-re/flash.py`
(Apache-2.0), which implement the JieLi ENC/SFC scheme documented by
kagaimiq/jielie. Usage:
    python3 probes/jl_flash.py flash.bin outdir
"""
import os
import struct
import sys


def crc16(data, crc=0):
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    return crc


def enc(buf, off, size, key=0xFFFF):
    for i in range(size):
        buf[off + i] ^= key & 0xFF
        key = ((key << 1) ^ (0x1021 if key & 0x8000 else 0)) & 0xFFFF
    return key


def sfc(buf, off, size, base, key, bs=32):
    for i in range(0, size, bs):
        enc(buf, off + i, min(size - i, bs), key ^ (((off + i - base) >> 2) & 0xFFFF))


def chipkey_decode(d):
    s = sum(d[:16]) & 0xFF
    s = 0xAA if s >= 0xE0 else 0x55 if s <= 0x10 else s
    return sum(1 << i for i in range(16) if (d[16 + i] ^ d[15 - i]) < s)


def nts(b):
    return b.split(b"\0")[0].decode("latin1")


def entry(buf, off):
    hcrc, hdr = struct.unpack_from("<H30s", buf, off)
    dcrc, eoff, size, flags, resvd, idx, name = struct.unpack("<HIIBBH16s", hdr)
    return dict(ok=crc16(hdr) == hcrc, hdr=off, dcrc=dcrc, off=eoff, size=size,
                flags=flags, resvd=resvd, idx=idx, name=nts(name))


def main(src, out):
    fw = bytearray(open(src, "rb").read())
    os.makedirs(out, exist_ok=True)
    base = None
    for off in (0, 0x1000, 0x10000):
        h = bytearray(fw[off:off + 32])
        enc(h, 0, 32)
        if crc16(h[2:]) == struct.unpack_from("<H", h)[0]:
            base = off
            break
    print("base", hex(base) if base is not None else None)
    if base is None:
        sys.exit("no JLFS header")
    h = bytes(h[:4]) + bytes(fw[base + 4:base + 8]) + bytes(h[8:16]) + bytes(fw[base + 16:base + 32])
    print(struct.unpack("<HH4sIBBBB16s", h))
    fw[base:base + 32] = h

    off = base + 32
    chipkey = None
    appbase = None
    while True:
        enc(fw, off, 32)
        e = entry(fw, off)
        print("top", e)
        data = e["off"] + base
        if e["name"] == "isd_config.ini":
            ck = fw[data:data + 32]
            if crc16(ck) == struct.unpack_from("<H", fw, data + 32)[0]:
                chipkey = chipkey_decode(ck)
                print("chipkey %04x" % chipkey)
            open(f"{out}/isd_config.ini.bin", "wb").write(fw[data:data + e["size"]])
        if e["name"] == "app_dir_head" and appbase is None:
            appbase = data
        if e["idx"]:
            break
        off += 32

    off = appbase
    dec = appbase
    first = True
    while True:
        nxt = (off + 32 + 31) & ~31
        if dec < nxt:
            sfc(fw, dec, nxt - dec, appbase, chipkey)
            dec = nxt
        e = entry(fw, off)
        print("app", e)
        if not e["ok"]:
            break
        end = off + e["size"]
        end2 = end if e["idx"] else (end + 32 + 31) & ~31
        if dec < end2:
            sfc(fw, dec, end2 - dec, appbase, chipkey)
            dec = end2
        if first:
            print("entry point %#x" % e["off"])
            sub = off + 32
            while True:
                a = entry(fw, sub)
                print("   ", a)
                d0 = off + a["off"]
                if a["flags"] == 0x82:
                    blob = bytes(fw[d0:d0 + a["size"]])
                    print("     crc ok", crc16(blob) == a["dcrc"])
                    open(f"{out}/{a['name']}", "wb").write(blob)
                if a["idx"] or not a["ok"]:
                    break
                sub += 32
            first = False
        else:
            open(f"{out}/{e['name']}.blk", "wb").write(fw[off:end])
        if e["idx"]:
            break
        off = end
    open(f"{out}/decrypted.bin", "wb").write(fw)


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2])
