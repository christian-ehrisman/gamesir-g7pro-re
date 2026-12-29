#!/usr/bin/env python3
"""Two-slot firmware update over the controller's USB console (stdlib only).

  scripts/g7-ota.py status                 running slot + both slot headers
  scripts/g7-ota.py send SLOT.bin [--commit]
                                           write the image into the inactive
                                           slot and verify it; --commit then
                                           asks you to hold View+Menu for 2 s
                                           and reboots into the new slot
  scripts/g7-ota.py commit                 install a verified image (same
                                           View+Menu confirm, fresh 30 s)
  scripts/g7-ota.py rd ADDR LEN            raw flash bytes (hex, LEN <= 0x40)

SLOT.bin is the slot image from `scripts/g7.sh pack`
(impl/g7pro-fw/build/g7pro-slot.bin): 32-byte header + stream.  Protocol and
safety: include/g7_ota.h, src/target/g7_ota_target.c, notes/27.
"""
import argparse
import base64
import glob
import importlib.util
import os
import re
import select
import sys
import termios
import time
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SECTOR = 0x1000
LINE_BYTES = 42          # 56 base64 chars: "ota d " + 56 + "\n" = 63 bytes
PACKET = 64              # USB max packet; lines stay below it (see line())
SLOT_MAX = 0x75000


def load_g7image():
    path = os.path.join(ROOT, "impl", "g7pro-fw", "tools", "g7image.py")
    spec = importlib.util.spec_from_file_location("g7image", path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


class Port:
    def __init__(self, path=None):
        if not path:
            c = sorted(glob.glob("/dev/cu.usbmodemG7PRO*"))
            if not c:
                sys.exit("no /dev/cu.usbmodemG7PRO* port: is the controller on USB in custom firmware?")
            path = c[0]
        self.fd = os.open(path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        try:
            a = termios.tcgetattr(self.fd)
            a[0] = a[1] = a[3] = 0
            a[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
            a[6][termios.VMIN] = 0
            a[6][termios.VTIME] = 0
            termios.tcsetattr(self.fd, termios.TCSANOW, a)
        except termios.error:
            pass
        self.buf = b""
        self.drain(0.3)

    def write(self, data):
        while data:
            try:
                n = os.write(self.fd, data)
                data = data[n:]
            except BlockingIOError:
                select.select([], [self.fd], [], 1.0)

    def lines(self, timeout):
        end = time.monotonic() + timeout
        while True:
            while b"\n" in self.buf:
                line, self.buf = self.buf.split(b"\n", 1)
                yield line.decode("latin1").strip()
            left = end - time.monotonic()
            if left <= 0:
                return
            r, _, _ = select.select([self.fd], [], [], min(left, 0.2))
            if r:
                try:
                    self.buf += os.read(self.fd, 4096)
                except BlockingIOError:
                    pass

    def drain(self, secs):
        for _ in self.lines(secs):
            pass

    def cmd(self, text):
        self.write(text.encode() + b"\n")

    def ask(self, text, pattern, timeout=5.0, show=False):
        """Send text, return the first matching line's match (or None)."""
        if text:
            self.cmd(text)
        rx = re.compile(pattern)
        for line in self.lines(timeout):
            if show and ota_text(line):
                print("  " + ota_text(line))
            m = rx.search(line)
            if m:
                return m
        return None

    def close(self):
        os.close(self.fd)


def line(cmd, args):
    """One console line as one short USB packet (at most 63 bytes).

    Measured limits of the firmware's CDC receive (notes/27): the packet after
    a full 64-byte packet stalls until the console's jam healer drops it, and
    streaming lines jams the same way (usbdiag kind 3, rxcsr 0003, rxcount 0).
    So every line stays shorter than a packet and only one is in flight
    (send_sector waits for the device's ack)."""
    s = f"{cmd} {args}\n".encode()
    if len(s) >= PACKET:
        raise ValueError("line too long for one short packet")
    return s


def ota_text(line):
    """The reply part of a console line ("12.345 ota: ..." -> "ota: ..."), or None."""
    i = line.find("ota: ")
    return line[i:] if i >= 0 else None


def check_image(data):
    g = load_g7image()
    if len(data) < 64 or len(data) > SLOT_MAX:
        sys.exit(f"image is {len(data)} bytes; a slot holds 64..{SLOT_MAX:#x}")
    h = bytearray(data[:32])
    g.enc(h, 0, 32)
    e = g.parse_entry(h, 0)
    if not e["ok"] or e["idx"] != 0xFFFF or e["size"] + 32 != len(data):
        sys.exit("not a slot image (header invalid or size mismatch): use build/g7pro-slot.bin")
    if g.crc16(data[32:]) != e["off"] & 0xFFFF:
        sys.exit("slot image stream crc16 does not match its header")
    return e


def cmd_status(p):
    p.cmd("ota status")
    for line in p.lines(3.0):
        t = ota_text(line)
        if t:
            print(t)
            if t.startswith("ota: slot B "):
                break


def send_sector(p, off, chunk):
    """One sector, stop-and-wait: the device acks every line ("ota: d <bytes>")
    and the next line goes out only then, so at most one OUT packet is ever
    unread.  Returns "ok" or the device's error text."""
    lines = [line("ota w", f"{off:x} {len(chunk):x} {zlib.crc32(chunk):x}")]
    lines += [line("ota d", base64.b64encode(chunk[i:i + LINE_BYTES]).decode())
              for i in range(0, len(chunk), LINE_BYTES)]
    for k, text in enumerate(lines):
        p.write(text)
        if k == len(lines) - 1:
            m = p.ask(None, rf"ota: w {off:x} (ok|ERR.*)$", timeout=10.0)
        else:
            m = p.ask(None, rf"ota: (?:d {k * LINE_BYTES:x}|w {off:x} (ERR.*))$", timeout=2.0)
        if not m:
            return "no reply"
        if m.group(1):
            return m.group(1)
    return "no result"


def cmd_send(p, path, commit):
    data = open(path, "rb").read()
    e = check_image(data)
    crc = zlib.crc32(data)
    print(f"image {path}: {len(data)} bytes, crc32 {crc:08x}, stream crc16 {e['off'] & 0xFFFF:04x}")
    p.cmd("ota abort")                      # drop any half-finished session
    p.drain(0.5)
    m = p.ask(f"ota begin {len(data):x} {crc:x}", r"ota: begin (ok target=(\w+).*version=(\d+)|ERR.*)", show=True)
    if not m or not m.group(1).startswith("ok"):
        sys.exit("begin failed: " + (m.group(0) if m else "no reply"))
    target = int(m.group(2), 16)
    print(f"writing slot {'A' if target == 0x11000 else 'B'} at {target:#x}, new version {m.group(3)}")
    t0 = time.monotonic()
    for off in range(0, len(data), SECTOR):
        chunk = data[off:off + SECTOR]
        for attempt in range(3):
            why = send_sector(p, off, chunk)
            if why == "ok":
                break
            print(f"\n  sector {off:#x}: {why}, resending")
            p.drain(4.0)                    # let a timeout or a console heal pass
        else:
            p.cmd("ota abort")
            sys.exit(f"sector {off:#x}: failed 3 times (aborted; the running slot is untouched)")
        done = off + len(chunk)
        rate = done / max(time.monotonic() - t0, 1e-3) / 1024
        print(f"\r  {done * 100 // len(data):3d}%  {done:#x}/{len(data):#x}  {rate:.1f} KiB/s", end="", flush=True)
    print()
    m = p.ask("ota end", r"ota: end (ok.*|ERR.*)", timeout=60.0)
    if not m or not m.group(1).startswith("ok"):
        sys.exit("verify failed: " + (m.group(0) if m else "no reply"))
    print(m.group(0))
    if not commit:
        print("verified, not installed: run `scripts/g7-ota.py commit` to install")
        return
    cmd_commit(p)


def cmd_commit(p, wait=300):
    """Arm the firmware's 30 s confirm window, re-arming it until `wait` seconds
    have passed: people are not always at the controller the moment it opens.
    The View+Menu hold on the controller stays the only way to install."""
    deadline = time.monotonic() + wait
    print(f"\n>>> On the controller: hold View + Menu together for 2 seconds (within {wait // 60} min). <<<\n")
    while True:
        m = p.ask("ota commit", r"ota: (confirm:.*|commit ERR.*)")
        if not m or not m.group(1).startswith("confirm"):
            sys.exit("commit refused: " + (m.group(0) if m else "no reply"))
        m = p.ask(None, r"ota: (commit ok.*|commit ERR.*|confirm timed out.*)", timeout=40.0)
        if m and m.group(1).startswith("confirm timed out") and time.monotonic() < deadline:
            continue
        break
    if not m or not m.group(1).startswith("commit ok"):
        sys.exit("not installed: " + (m.group(0) if m else "no reply"))
    print(m.group(0))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port")
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("status")
    c = sub.add_parser("commit")
    c.add_argument("--wait", type=int, default=300, help="seconds to keep the confirm open")
    s = sub.add_parser("send")
    s.add_argument("image")
    s.add_argument("--commit", action="store_true")
    r = sub.add_parser("rd")
    r.add_argument("addr")
    r.add_argument("len")
    a = ap.parse_args()
    p = Port(a.port)
    try:
        if a.cmd == "status":
            cmd_status(p)
        elif a.cmd == "send":
            cmd_send(p, a.image, a.commit)
        elif a.cmd == "commit":
            cmd_commit(p, a.wait)
        else:
            p.cmd(f"ota rd {int(a.addr, 16):x} {int(a.len, 16):x}")
            for line in p.lines(2.0):
                if ota_text(line):
                    print(ota_text(line))
    finally:
        p.close()
    if a.cmd == "commit" or (a.cmd == "send" and a.commit):
        print("rebooting; waiting for the console to come back")
        for _ in range(50):                     # gone (reboot ~0.8 s after commit)
            if not glob.glob("/dev/cu.usbmodemG7PRO*"):
                break
            time.sleep(0.1)
        for _ in range(40):
            time.sleep(1)
            if glob.glob("/dev/cu.usbmodemG7PRO*"):
                time.sleep(2)
                p = Port(a.port)
                cmd_status(p)
                p.close()
                break
        else:
            print("console did not come back within 40 s")


if __name__ == "__main__":
    main()
