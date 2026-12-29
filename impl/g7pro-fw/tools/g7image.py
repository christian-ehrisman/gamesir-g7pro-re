#!/usr/bin/env python3
"""g7image.py — offline flash-image packer/verifier for the GameSir G7 Pro (BR23).

The G7 Pro controller (JieLi AC695X / BR23, 1 MiB SPI NOR, chip key 0x4317)
runs a triple JLFS header (copies at 0x0, 0x1000, 0x10000); the active
header at 0x10000 lists two app slots.  Slot A (0x11020) is erased; slot B
is the live one:

    dirhead   0x86000  (32 B, ENC key 0xFFFF, all-0xFF name)
    area      0x86020  app_area_head, SFC key 0x4317, stream from 0x86020
              ..0xe5e67  app.bin + cfg_tool.bin + VM/PRCT/BTIF sub-entries
              0xe5e68..0xee5d8  chained `tone` area (flags 0x83, 27 sub-entries)
              0xee5d8..0xee7b7  chained `eq_cfg_hw.bin` inline blob (idx 1)
              ..0xee7b6  end of SFC stream (0x68797 bytes total)

`dirhead.dcrc` / `.off` cover the decrypted / encrypted whole SFC stream
(`size` bytes); the first block (`app_area_head`) has its own dcrc over
bytes [32:size].

This tool replaces app.bin inside the active slot *without moving anything*:
app.bin keeps its offset (0xC0, XIP 0x1E000C0), cfg_tool.bin keeps its stock
offset and contents, the `tone` area and `eq_cfg_hw.bin` stay at their stock
offsets, and only the affected CRCs + the SFC stream are recomputed.  The
new app must fit in the old app.bin space (stock slot 391,684 bytes; our
current firmware is ~47 KiB).

Commands:
  g7image.py slots FLASH                 inspect header/slots/entries
  g7image.py verify FLASH [EXPECTED_APP] decrypt + verify every CRC
  g7image.py roundtrip STOCK [OUT]       rebuild stock slot with its own app;
                                         output must be byte-identical
  g7image.py pack STOCK APP OUT [--area-out PATH] [--expect-sha256 HEX]
                                         replace active slot's app.bin;
                                         writes full 1 MiB image + optional
                                         area payload (dirhead+stream) for
                                         UBOOT write at dirhead address

Derived from muhchaudhary/c2-open-firmware `fw-re/mkufw.py` + `fw-re/jl.py`
(Apache-2.0), itself based on kagaimiq/jielie's documentation of the
JieLi ENC/SFC cipher and CRC16.
"""
import argparse
import hashlib
import os
import struct
import sys

XIP_BASE = 0x1E00000
APP_OFF = 0x1E000C0 - XIP_BASE   # 0xC0: stock app.bin offset inside the area
APP_FLAGS = 0x82                  # inline data blob
AREA_FLAGS = 0x83                 # area head (app_area_head, tone)
HDR_FORMAT = 0x0220
STOCK_SHA256 = "e158b1b4f264257bd62555f9d53393661d88e289457e773868d870e3f640bc16"


# ---- JieLi ENC / SFC / CRC16 primitives --------------------------------------
def crc16(data, crc=0):
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    return crc


def enc(buf, off, size, key=0xFFFF):
    """XOR an ENC/SFC stream into buf[off:off+size]; returns the next key."""
    for i in range(size):
        buf[off + i] ^= key & 0xFF
        key = ((key << 1) ^ (0x1021 if key & 0x8000 else 0)) & 0xFFFF
    return key


def sfc(buf, off, size, base, key, bs=32):
    """SFC cipher: 32-byte blocks, block key = key ^ ((pos - base) >> 2)."""
    for i in range(0, size, bs):
        enc(buf, off + i, min(size - i, bs), key ^ (((off + i - base) >> 2) & 0xFFFF))


def chipkey_decode(d):
    s = sum(d[:16]) & 0xFF
    s = 0xAA if s >= 0xE0 else 0x55 if s <= 0x10 else s
    return sum(1 << i for i in range(16) if (d[16 + i] ^ d[15 - i]) < s)


def nts(b):
    return b.split(b"\0")[0].decode("latin1")


def parse_entry(buf, off):
    """Parse one 32-byte JLFS entry (already decrypted) at buf[off]."""
    hcrc, hdr = struct.unpack_from("<H30s", buf, off)
    dcrc, eoff, size, flags, resvd, idx, name = struct.unpack("<HIIBBH16s", hdr)
    return dict(ok=crc16(hdr) == hcrc, hcrc=hcrc, dcrc=dcrc, off=eoff, size=size,
                flags=flags, resvd=resvd, idx=idx,
                name=nts(name), raw_name=name)


def set_entry_fields(buf, off, **kw):
    """Update entry fields at buf[off] and refresh its header CRC."""
    fields = {k: kw[k] for k in ("dcrc", "off", "size", "flags", "resvd", "idx") if k in kw}
    if fields:
        dcrc, eoff, size, flags, resvd, idx, _ = struct.unpack_from(
            "<HIIBBH16s", buf, off + 2)
        if "dcrc" in fields:
            dcrc = fields["dcrc"]
        if "off" in fields:
            eoff = fields["off"]
        if "size" in fields:
            size = fields["size"]
        if "flags" in fields:
            flags = fields["flags"]
        if "resvd" in fields:
            resvd = fields["resvd"]
        if "idx" in fields:
            idx = fields["idx"]
        name = bytes(buf[off + 16:off + 32])
        struct.pack_into("<HIIBBH16s", buf, off + 2, dcrc, eoff, size, flags, resvd, idx, name)
    hcrc = crc16(bytes(buf[off + 2:off + 32]))
    struct.pack_into("<H", buf, off, hcrc)


def make_entry(dcrc, off, size, flags, resvd, idx, raw_name):
    assert len(raw_name) == 16
    body = struct.pack("<HIIBBH16s", dcrc, off, size, flags, resvd, idx, raw_name)
    return struct.pack("<H", crc16(body)) + body


# ---- JLFS container / slot parsing -------------------------------------------
def decode_header(raw):
    h = bytearray(raw[:32])
    enc(h, 0, 32)
    return h


def jlfs_header_ok(fw, off):
    if off + 32 > len(fw):
        return False
    h = decode_header(fw[off:off + 32])
    return (crc16(h[2:]) == struct.unpack_from("<H", h)[0]
            and struct.unpack_from("<H", h, 2)[0] == HDR_FORMAT)


def parse_top(fw, base):
    """Walk the top-level entry list at base+32 (each entry ENC key 0xFFFF)."""
    tops, chipkey = [], None
    off = base + 32
    while True:
        raw = fw[off:off + 32]
        if len(raw) < 32:
            raise ValueError("top-level entry list runs off the image")
        g = bytearray(raw)
        enc(g, 0, 32)
        e = parse_entry(g, 0)
        tops.append(e)
        data = base + e["off"]
        if e["name"] == "isd_config.ini":
            ck = fw[data:data + 32]
            if crc16(ck) == struct.unpack_from("<H", fw, data + 32)[0]:
                chipkey = chipkey_decode(ck)
        if not e["ok"] or e["idx"]:
            break
        off += 32
    if chipkey is None:
        raise ValueError("could not decode chip key from isd_config.ini")
    return tops, chipkey


def find_running_base(fw, chipkey_expected=None):
    """Pick the JLFS header copy whose relative offsets resolve to a real slot."""
    errors = []
    for base in (0x10000, 0x1000, 0):
        if not jlfs_header_ok(fw, base):
            errors.append("%#x: no valid JLFS header" % base)
            continue
        try:
            tops, key = parse_top(fw, base)
            if chipkey_expected is not None and key != chipkey_expected:
                raise ValueError("chip key %04x != expected %04x" % (key, chipkey_expected))
            if not any(t["name"].startswith("app_dir_head") for t in tops):
                raise ValueError("no app_dir_head entry")
            # require at least one slot whose dirhead + app_area_head decrypt
            if not slot_candidates(fw, base, tops, key):
                raise ValueError("no valid app slot")
            return base, tops, key
        except ValueError as exc:
            errors.append("%#x: %s" % (base, exc))
    raise ValueError("no usable JLFS header: " + "; ".join(errors))


def slot_candidates(fw, base, tops, chipkey):
    out = []
    for i, t in enumerate(tops):
        if t["name"].startswith("app_dir_head"):
            area = base + t["off"]
            if area < 32 or area + 32 > len(fw):
                continue
            d_raw = bytearray(fw[area - 32:area])
            enc(d_raw, 0, 32)
            d = parse_entry(d_raw, 0)
            if (not d["ok"] or d["idx"] != 0xFFFF or d["raw_name"] != b"\xff" * 16
                    or d["size"] < 32 or area + d["size"] > len(fw)):
                continue
            plain = bytearray(fw[area:area + d["size"]])
            sfc(plain, 0, len(plain), 0, chipkey)
            if crc16(plain) != d["dcrc"]:
                continue
            # dirhead "off" = enc_crc | version << 16 (version bumped by the
            # two-slot updater, include/g7_ota.h)
            if crc16(fw[area:area + d["size"]]) != d["off"] & 0xFFFF:
                continue
            head = parse_entry(plain, 0)
            if (not head["ok"] or head["name"] != "app_area_head"
                    or head["size"] > len(plain)
                    or crc16(plain[32:head["size"]]) != head["dcrc"]):
                continue
            out.append(dict(tops_index=i, top=t, name=t["name"], area=area,
                            version=d["off"] >> 16,
                            dirhead_addr=area - 32, dirhead=d, plain=plain,
                            head=head))
    return out


def select_slot(fw, base, tops, chipkey, want=None):
    slots = slot_candidates(fw, base, tops, chipkey)
    if not slots:
        raise ValueError("no valid app slot found")
    if want in (None, "auto"):
        # UBOOT boots the valid slot with the highest header version (the
        # two-slot updater zeroes the old header, so normally only one is valid)
        return max(slots, key=lambda s: s["version"]), slots
    matches = [s for s in slots if s["name"] == want or s["name"].endswith(want)]
    if not matches:
        raise ValueError("requested slot %r not found (valid: %s)"
                         % (want, ", ".join(s["name"] for s in slots)))
    return matches[0], slots


def parse_subs(plain, head):
    subs = []
    off = 32
    while off + 32 <= head["size"]:
        e = parse_entry(plain, off)
        subs.append((off, e))
        if not e["ok"] or e["idx"]:
            break
        off += 32
    return subs


def check_tail(plain, start, total):
    """Check everything chained after app_area_head up to the stream end.

    Stock slot B has: a `tone` area (flags 0x83, dcrc over [32:size], 27
    sub-entries) followed by an inline `eq_cfg_hw.bin` entry (flags 0x82,
    idx=1, data at +off; its `size` field is 32 + stored blob length, and
    the blob CRC covers the stored bytes to the end of the stream).
    """
    t = start
    blocks = []
    while t < total:
        e = parse_entry(plain, t)
        if not e["ok"]:
            raise ValueError("bad chained entry at stream offset %#x" % t)
        if e["flags"] == AREA_FLAGS:
            if e["size"] < 32 or t + e["size"] > total:
                raise ValueError("chained area %r size %#x out of range" % (e["name"], e["size"]))
            dc = crc16(plain[t + 32:t + e["size"]])
            if dc != e["dcrc"]:
                raise ValueError("chained area %r dcrc %04x != %04x"
                                 % (e["name"], dc, e["dcrc"]))
            blocks.append(("area", t, e))
            t += e["size"]
            continue
        if e["flags"] == APP_FLAGS and e["idx"]:
            data_off = t + e["off"]
            if data_off > total or e["off"] < 32:
                raise ValueError("chained blob %r data out of range" % e["name"])
            stored = total - data_off
            dc = crc16(plain[data_off:total])
            if dc != e["dcrc"]:
                raise ValueError("chained blob %r dcrc %04x != %04x"
                                 % (e["name"], dc, e["dcrc"]))
            if e["size"] != stored and e["size"] != stored + 32:
                raise ValueError("chained blob %r size field %#x vs stored %#x"
                                 % (e["name"], e["size"], stored))
            blocks.append(("blob", t, e))
            t = total
            break
        raise ValueError("unexpected chained entry %r flags %#x at %#x"
                         % (e["name"], e["flags"], t))
    if t != total:
        raise ValueError("chained entries end at %#x, stream end is %#x" % (t, total))
    return blocks


def slot_report(fw, slot, key):
    plain = slot["plain"]
    head = slot["head"]
    lines = []
    lines.append("slot %s: area %#x  dirhead %#x  stream %#x bytes (chip key %04x)"
                 % (slot["name"], slot["area"], slot["dirhead_addr"],
                    slot["dirhead"]["size"], key))
    lines.append("  app_area_head off=%#x size=%#x dcrc=%04x"
                 % (head["off"], head["size"], head["dcrc"]))
    subs = parse_subs(plain, head)
    for off, e in subs:
        extra = ""
        if e["flags"] == APP_FLAGS:
            data = plain[e["off"]:e["off"] + e["size"]]
            extra = "  dcrc_match=%s" % (crc16(data) == e["dcrc"])
        lines.append("  sub %-12s off=%#x size=%#x flags=%#x resvd=%#x idx=%#x crc_ok=%s%s"
                     % (e["name"], e["off"], e["size"], e["flags"], e["resvd"],
                        e["idx"], e["ok"], extra))
    try:
        blocks = check_tail(plain, head["size"], len(plain))
        for kind, off, e in blocks:
            lines.append("  chained %s %-14s at +%#x (flash %#x) size=%#x flags=%#x idx=%#x"
                         % (kind, e["name"], off, slot["area"] + off,
                            e["size"], e["flags"], e["idx"]))
    except ValueError as exc:
        lines.append("  chained entries: ERROR %s" % exc)
    return lines, subs


# ---- pack / verify -----------------------------------------------------------
def pack(stock, custom_app, want_slot=None, expect_sha256=None):
    if expect_sha256:
        have = hashlib.sha256(stock).hexdigest()
        if have != expect_sha256.lower():
            raise ValueError("stock flash sha256 %s != expected %s" % (have, expect_sha256))
    fw = bytearray(stock)
    base, tops, key = find_running_base(fw)
    slot, slots = select_slot(fw, base, tops, key, want_slot)
    area = slot["area"]
    dirhead = slot["dirhead"]
    total = dirhead["size"]
    plain = slot["plain"]
    plain = bytearray(plain)
    head = parse_entry(plain, 0)
    A = head["size"]

    subs = parse_subs(plain, head)
    sub_by_name = {e["name"]: (off, e) for off, e in subs}
    if "app.bin" not in sub_by_name or "cfg_tool.bin" not in sub_by_name:
        raise ValueError("slot %s has no app.bin / cfg_tool.bin sub-entry" % slot["name"])
    app_sub_off, app_sub = sub_by_name["app.bin"]
    cfg_sub_off, cfg_sub = sub_by_name["cfg_tool.bin"]
    if app_sub["flags"] != APP_FLAGS or cfg_sub["flags"] != APP_FLAGS:
        raise ValueError("app.bin/cfg_tool.bin entries are not inline blobs")
    old_blob = bytes(plain[app_sub["off"]:app_sub["off"] + app_sub["size"]])
    if crc16(old_blob) != app_sub["dcrc"]:
        raise ValueError("stock app.bin dcrc mismatch (corrupt stock image?)")
    cfg_blob = bytes(plain[cfg_sub["off"]:cfg_sub["off"] + cfg_sub["size"]])
    if crc16(cfg_blob) != cfg_sub["dcrc"]:
        raise ValueError("stock cfg_tool.bin dcrc mismatch (corrupt stock image?)")

    if app_sub["off"] != APP_OFF:
        raise ValueError("stock app.bin offset %#x != expected %#x"
                         % (app_sub["off"], APP_OFF))
    if len(custom_app) > cfg_sub["off"] - app_sub["off"]:
        raise ValueError("custom app %d bytes does not fit: slot app.bin space is %d bytes"
                         % (len(custom_app), cfg_sub["off"] - app_sub["off"]))
    if len(custom_app) == 0:
        raise ValueError("custom app is empty")
    if not cfg_sub["off"] >= app_sub["off"] + app_sub["size"]:
        raise ValueError("cfg_tool.bin overlaps app.bin")

    check_tail(plain, A, total)

    # Replace app.bin in place; pad the leftover space with erased-flash 0xFF.
    plain[app_sub["off"]:app_sub["off"] + len(custom_app)] = custom_app
    if len(custom_app) < cfg_sub["off"] - app_sub["off"]:
        plain[app_sub["off"] + len(custom_app):cfg_sub["off"]] = b"\xff" * (
            cfg_sub["off"] - (app_sub["off"] + len(custom_app)))

    set_entry_fields(plain, app_sub_off, dcrc=crc16(custom_app), size=len(custom_app))
    # app_area_head's dcrc covers bytes [32:size] of the plain area.
    head_dcrc = crc16(plain[32:A])
    set_entry_fields(plain, 0, dcrc=head_dcrc)

    # Re-encrypt the complete SFC stream from the area start.
    encrypted = bytearray(plain)
    sfc(encrypted, 0, total, 0, key)
    if crc16(encrypted) != slot["dirhead"]["off"] & 0xFFFF and custom_app == old_blob:
        raise AssertionError("re-encryption changed an unchanged stock slot")

    # Update the dirhead (ENC key 0xFFFF) over the whole stream.
    new_dirhead = bytearray(make_entry(
        crc16(plain), crc16(encrypted), total, 0xFF, 0xFF, 0xFFFF,
        b"\xff" * 16))
    enc(new_dirhead, 0, 32, 0xFFFF)

    out = bytearray(fw)
    out[area - 32:area] = new_dirhead
    out[area:area + total] = encrypted
    meta = dict(base=base, key=key, slot=slot["name"], area=area,
                dirhead_addr=area - 32, region_len=total,
                write_addr=area - 32, write_len=32 + total,
                app_off=APP_OFF, app_size=len(custom_app),
                cfg_off=cfg_sub["off"], cfg_size=cfg_sub["size"],
                head_size=A, head_dcrc=head_dcrc)
    return bytes(out), meta


def verify(fw, expected_app=None, want_slot=None):
    lines = []
    try:
        base, tops, key = find_running_base(fw)
    except ValueError as exc:
        return False, ["FAILED: %s" % exc], {}
    lines.append("JLFS base %#x  chip key %04x" % (base, key))
    ok = True
    for t in tops:
        data_ok = True
        detail = ""
        if t["name"] == "uboot.boot":
            raw = bytes(fw[base + t["off"]:base + t["off"] + t["size"]])
            # uboot.boot: 16-byte header and body are ENC'd separately with key
            # 0xFFFF; stock stores the CRC of the decoded file in its entry,
            # while c2's mkimage stored the CRC of the encoded bytes.
            dec = bytearray(raw[:16])
            enc(dec, 0, 16, 0xFFFF)
            body = bytearray(raw[16:])
            enc(body, 0, len(body), 0xFFFF)
            decoded = bytes(dec) + bytes(body)
            data_ok = crc16(raw) == t["dcrc"] or crc16(decoded) == t["dcrc"]
            hdr = struct.unpack_from("<HHIII", decoded)
            own = crc16(decoded[16:]) == (hdr[4] & 0xFFFF) and crc16(decoded[:14]) == (hdr[4] >> 16)
            data_ok = data_ok and own
            detail = " own_crc=%s" % own
        elif t["name"] == "isd_config.ini":
            data = fw[base + t["off"]:base + t["off"] + t["size"]]
            data_ok = crc16(data) == t["dcrc"]
        good = t["ok"] and data_ok
        ok = ok and good
        lines.append("  top %-14s ok=%s data_ok=%s%s off=%#x size=%#x"
                     % (t["name"], t["ok"], data_ok, detail, t["off"], t["size"]))
    slots = slot_candidates(fw, base, tops, key)
    if not slots:
        return False, lines + ["  no valid app slot"], {}
    lines.append("valid slot(s): %s" % ", ".join(s["name"] for s in slots))
    slot, _ = select_slot(fw, base, tops, key, want_slot)
    s_lines, subs = slot_report(fw, slot, key)
    lines += s_lines
    plain = slot["plain"]
    head = slot["head"]
    ok = ok and crc16(plain) == slot["dirhead"]["dcrc"]
    ok = ok and crc16(fw[slot["area"]:slot["area"] + slot["dirhead"]["size"]]) == slot["dirhead"]["off"] & 0xFFFF
    ok = ok and crc16(plain[32:head["size"]]) == head["dcrc"]
    for _, e in subs:
        ok = ok and e["ok"]
        if e["flags"] == APP_FLAGS:
            blob = plain[e["off"]:e["off"] + e["size"]]
            ok = ok and crc16(blob) == e["dcrc"]
    try:
        check_tail(plain, head["size"], len(plain))
        tail_ok = True
    except ValueError as exc:
        tail_ok = False
        lines.append("  tail ERROR: %s" % exc)
    ok = ok and tail_ok
    sub_by_name = {e["name"]: e for _, e in subs}
    app = sub_by_name.get("app.bin")
    if app:
        blob = bytes(plain[app["off"]:app["off"] + app["size"]])
        if expected_app is not None:
            match = blob == expected_app
            lines.append("  app.bin == expected app: %s (%d bytes)" % (match, len(blob)))
            ok = ok and match
        lines.append("  app.bin sha256 %s" % hashlib.sha256(blob).hexdigest())
        meta = dict(base=base, key=key, slot=slot["name"], area=slot["area"],
                    dirhead_addr=slot["area"] - 32,
                    region_len=slot["dirhead"]["size"],
                    write_addr=slot["area"] - 32,
                    write_len=32 + slot["dirhead"]["size"],
                    app_size=app["size"], app_dcrc=app["dcrc"])
    else:
        meta = {}
    return ok, lines, meta


def cmd_slots(args):
    fw = open(args.flash, "rb").read()
    base, tops, key = find_running_base(fw)
    print("JLFS base %#x  chip key %04x  flash %#x bytes" % (base, key, len(fw)))
    for i, t in enumerate(tops):
        print("  top[%d] %-14s ok=%s off=%#x size=%#x flags=%#x resvd=%#x idx=%#x"
              % (i, t["name"], t["ok"], t["off"], t["size"], t["flags"],
                 t["resvd"], t["idx"]))
    slots = slot_candidates(fw, base, tops, key)
    for s in slots:
        lines, _ = slot_report(fw, s, key)
        print("\n".join(lines))
    if not slots:
        print("no valid app slots")
        return 1
    return 0


def cmd_verify(args):
    fw = open(args.flash, "rb").read()
    exp = open(args.app, "rb").read() if args.app else None
    ok, lines, _ = verify(fw, expected_app=exp, want_slot=args.slot)
    print("\n".join(lines))
    print("VERIFY %s" % ("OK" if ok else "FAILED"))
    return 0 if ok else 1


def cmd_roundtrip(args):
    stock = open(args.stock, "rb").read()
    base, tops, key = find_running_base(stock)
    slot, _ = select_slot(stock, base, tops, key, args.slot)
    plain = slot["plain"]
    head = slot["head"]
    subs = parse_subs(plain, head)
    app_sub = next(e for _, e in subs if e["name"] == "app.bin")
    stock_app = bytes(plain[app_sub["off"]:app_sub["off"] + app_sub["size"]])
    built, meta = pack(stock, stock_app, want_slot=args.slot)
    identical = built == stock
    print("stock %d bytes sha256 %s" % (len(stock), hashlib.sha256(stock).hexdigest()))
    print("slot %s area %#x dirhead %#x stream %#x app %d bytes"
          % (meta["slot"], meta["area"], meta["dirhead_addr"],
             meta["region_len"], len(stock_app)))
    print("roundtrip: rebuilt %d bytes, byte-identical=%s" % (len(built), identical))
    if args.out:
        open(args.out, "wb").write(built)
        print("wrote %s" % args.out)
    return 0 if identical else 1


def cmd_pack(args):
    stock = open(args.stock, "rb").read()
    app = open(args.app, "rb").read()
    expect = args.expect_sha256 if args.expect_sha256 is not None else STOCK_SHA256
    built, meta = pack(stock, app, want_slot=args.slot, expect_sha256=expect or None)
    ok, lines, vmeta = verify(built, expected_app=app, want_slot=args.slot)
    open(args.out, "wb").write(built)
    print("\n".join(lines))
    if args.area_out:
        area = bytes(built[meta["write_addr"]:meta["write_addr"] + meta["write_len"]])
        open(args.area_out, "wb").write(area)
        print("wrote area payload %s: %d bytes (write at SPI %#x)"
              % (args.area_out, len(area), meta["write_addr"]))
    print("packed app %d bytes -> slot %s at %#x (dirhead %#x, stream %#x); wrote %s"
          % (len(app), meta["slot"], meta["area"], meta["dirhead_addr"],
             meta["region_len"], args.out))
    print("VERIFY %s" % ("OK" if ok else "FAILED"))
    return 0 if ok else 1


def main():
    ap = argparse.ArgumentParser(description="G7 Pro offline flash image packer/verifier")
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("slots")
    p.add_argument("flash")
    p.set_defaults(func=cmd_slots)
    p = sub.add_parser("verify")
    p.add_argument("flash")
    p.add_argument("app", nargs="?")
    p.add_argument("--slot", default=None)
    p.set_defaults(func=cmd_verify)
    p = sub.add_parser("roundtrip")
    p.add_argument("stock")
    p.add_argument("out", nargs="?")
    p.add_argument("--slot", default=None)
    p.set_defaults(func=cmd_roundtrip)
    p = sub.add_parser("pack")
    p.add_argument("stock")
    p.add_argument("app")
    p.add_argument("out")
    p.add_argument("--area-out", default=None)
    p.add_argument("--slot", default=None)
    p.add_argument("--expect-sha256", default=None)
    p.set_defaults(func=cmd_pack)
    args = ap.parse_args()
    sys.exit(args.func(args))


if __name__ == "__main__":
    main()
