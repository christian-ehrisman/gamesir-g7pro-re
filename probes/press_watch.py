#!/usr/bin/env python3
"""Watch buttons and triggers live over the CDC console (stdlib only).

Keeps the controller's CDC port open, sends `keys` and `trig` every --every s,
and records every key bit seen pressed (raw1, active high) and each trigger's
highest raw ADC value and highest HID output.  Forgiving: it just watches for
--seconds, so the operator can press in any order and at any pace; it prints
the result at the end (and a line whenever something new shows up).

Used after the 48 MHz CPU clock change (notes/30) to check that the key scan
still sees presses and that both triggers reach full scale (TODO: full press
read 915-942, below the register's ~988-1006).

usage: probes/press_watch.py [--seconds 45] [--every 0.3]
"""
import argparse
import glob
import os
import re
import select
import sys
import termios
import time

KEYS = re.compile(r"keys: raw1=([0-9a-f]+) raw2=([0-9a-f]+)")
TRIG = re.compile(r"trig (LT|RT): raw=(\d+) v=(-?\d+) rest=(-?\d+) full=(-?\d+) "
                  r"lin=(-?\d+) out=(-?\d+) hid=(\d+)")


def open_port():
    ports = sorted(glob.glob("/dev/cu.usbmodemG7PRO*"))
    if not ports:
        sys.exit("no /dev/cu.usbmodemG7PRO* controller port")
    fd = os.open(ports[0], os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    try:
        a = termios.tcgetattr(fd)
        a[0] = a[1] = a[3] = 0
        a[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
        a[6][termios.VMIN] = 0
        a[6][termios.VTIME] = 0
        termios.tcsetattr(fd, termios.TCSANOW, a)
    except Exception:
        pass
    return fd


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--seconds", type=float, default=45.0)
    ap.add_argument("--every", type=float, default=0.3)
    a = ap.parse_args()
    fd = open_port()
    seen1 = 0
    polls = 0
    trig = {"LT": {"raw": 0, "hid": 0}, "RT": {"raw": 0, "hid": 0}}
    buf = b""
    t_end = time.monotonic() + a.seconds
    nxt = 0.0
    cmd = 0
    while time.monotonic() < t_end:
        now = time.monotonic()
        if now >= nxt:
            os.write(fd, (b"keys\r\n", b"trig\r\n")[cmd])
            cmd ^= 1
            polls += 1
            nxt = now + a.every / 2
        r, _, _ = select.select([fd], [], [], 0.05)
        if not r:
            continue
        try:
            buf += os.read(fd, 4096)
        except OSError:
            continue
        *lines, buf = buf.split(b"\n")
        for ln in lines:
            s = ln.decode(errors="replace")
            m = KEYS.search(s)
            if m:
                k = int(m.group(1), 16)
                new = k & ~seen1
                if new:
                    seen1 |= k
                    print(f"keys: new bits {new:08x} (all seen {seen1:08x})", flush=True)
                continue
            m = TRIG.search(s)
            if m:
                t = trig[m.group(1)]
                raw, hid = int(m.group(2)), int(m.group(8))
                if hid > t["hid"] or raw > t["raw"] + 20:
                    print(f"trig {m.group(1)}: raw {raw} hid {hid}", flush=True)
                t["raw"] = max(t["raw"], raw)
                t["hid"] = max(t["hid"], hid)
    os.close(fd)
    print(f"polls {polls}; key bits seen {seen1:08x} ({bin(seen1).count('1')} bits)")
    for n in ("LT", "RT"):
        print(f"{n}: max raw {trig[n]['raw']} max hid {trig[n]['hid']}")


if __name__ == "__main__":
    main()
