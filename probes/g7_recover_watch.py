#!/usr/bin/env python3
"""Watch for the GameSir G7 Pro controller on macOS and auto-trigger CDC `boot`.

The stale Stage-2 image may only expose its USB CDC console briefly before a
bad clock/BT init step wedges it (or it may wedge before enumeration).  This
watcher polls rapidly for the CDC device node, opens it as soon as it appears,
and blasts the `boot` console command (which calls nvram_set_boot_state(2) and
soft-resets into BR23 UBOOT `4c4a:2342`).  It also reports the other USB
identities seen during recovery (stock 3537:100a/1022, Code 43 0000:0002,
UBOOT 4c4a:2342).

Usage:
  probes/g7_recover_watch.py [--seconds 30] [--out probes/recover-watch.txt]

Start it BEFORE plugging the controller into the Mac / pressing power.
Exit code 0 if `4c4a:2342` UBOOT is observed, 2 on timeout, 3 on Ctrl-C.
"""
import argparse
import glob
import os
import re
import select
import subprocess
import sys
import termios
import time

# USB IDs (decimal) of identities that matter during recovery.
WATCH_IDS = {
    (0x3537, 0x01AB): "g7-cdc",
    (0x3537, 0x100A): "stock-100a",
    (0x3537, 0x1022): "stock-1022",
    (0x3537, 0x109C): "dongle-109c",
    (0x3537, 0x6701): "dongle-6701",
    (0x4C4A, 0x2342): "uboot-br23",
    (0x0000, 0x0002): "code43-0000-0002",
}
UBOOT_ID = (0x4C4A, 0x2342)
CDC_ID = (0x3537, 0x01AB)


def log(msg, out):
    line = f"[{time.strftime('%H:%M:%S')}] {msg}"
    print(line, flush=True)
    if out:
        out.write(line + "\n")
        out.flush()


def ioreg_devices():
    """Return [(vid, pid, name, location)] from ioreg -p IOUSB -l -w0."""
    try:
        raw = subprocess.run(
            ["ioreg", "-p", "IOUSB", "-l", "-w0"],
            capture_output=True, text=True, timeout=2).stdout
    except Exception:
        return []
    devs = []
    blocks = re.split(r"(?m)^\s*\+-o ", raw)
    for blk in blocks[1:]:
        name = blk.splitlines()[0].split("<class")[0].strip()
        vm = re.search(r'"idVendor" = (\d+)', blk)
        pm = re.search(r'"idProduct" = (\d+)', blk)
        lm = re.search(r'"locationID" = (\d+)', blk)
        nm = re.search(r'"USB Product Name" = "([^"]*)"', blk)
        if vm and pm:
            devs.append((int(vm.group(1)), int(pm.group(1)),
                         nm.group(1) if nm else name,
                         int(lm.group(1)) if lm else 0))
    return devs


def send_boot(port, out, seconds=4.0):
    log(f"opening {port} and sending `boot`", out)
    try:
        fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    except OSError as e:
        log(f"open failed: {e}", out)
        return
    try:
        attrs = termios.tcgetattr(fd)
        attrs[0] = 0
        attrs[1] = 0
        attrs[2] |= termios.CLOCAL | termios.CREAD
        attrs[3] = 0
        attrs[6][termios.VMIN] = 0
        attrs[6][termios.VTIME] = 0
        termios.tcsetattr(fd, termios.TCSANOW, attrs)
    except OSError:
        pass
    end = time.time() + seconds
    last_send = 0.0
    next_send = 0.0
    buf = b""
    while time.time() < end:
        now = time.time()
        if now >= next_send:
            # A blank line first drains/ticks the console; repeat `boot` in
            # case the first command arrives during USB enumeration.
            try:
                os.write(fd, b"\r\nboot\r\n")
            except OSError as e:
                log(f"write failed ({e}); device likely reset", out)
                break
            next_send = now + 0.15
        try:
            r, _, _ = select.select([fd], [], [], 0.02)
        except (OSError, ValueError):
            break
        if r:
            try:
                data = os.read(fd, 4096)
            except OSError as e:
                log(f"read failed ({e}); device likely reset", out)
                break
            if data:
                buf += data
                while b"\n" in buf:
                    line, buf = buf.split(b"\n", 1)
                    line = line.rstrip(b"\r").decode("utf-8", "replace")
                    log(f"cdc: {line}", out)
    try:
        os.close(fd)
    except OSError:
        pass
    if buf:
        log(f"cdc(partial): {buf.decode('utf-8', 'replace')}", out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--seconds", type=float, default=30.0)
    ap.add_argument("--out", default="probes/recover-watch.txt")
    args = ap.parse_args()

    out = open(args.out, "a", encoding="utf-8") if args.out else None
    log(f"watching for G7 Pro recovery USB identities for {args.seconds:.0f}s", out)
    start = time.time()
    end = start + args.seconds
    next_ioreg = 0.0
    known = {}
    cdc_attempted = set()
    uboot_seen = False

    while time.time() < end:
        now = time.time()
        ports = sorted(set(glob.glob("/dev/cu.usbmodem*") +
                           glob.glob("/dev/tty.usbmodem*")))
        for port in ports:
            if port not in cdc_attempted:
                cdc_attempted.add(port)
                send_boot(port, out, seconds=min(4.0, max(0.5, end - now)))
        if now >= next_ioreg:
            next_ioreg = now + 0.25
            devs = ioreg_devices()
            cur = {}
            for vid, pid, name, loc in devs:
                key = (vid, pid)
                if key in WATCH_IDS:
                    cur[(key, loc)] = (name, loc)
            for k, (name, loc) in cur.items():
                if k not in known:
                    tag = WATCH_IDS[k[0]]
                    log(f"USB seen: {tag} {k[0][0]:04x}:{k[0][1]:04x} "
                        f"name={name!r} location=0x{loc:x}", out)
            for k in known:
                if k not in cur:
                    tag = WATCH_IDS[k[0]]
                    log(f"USB gone: {tag} {k[0][0]:04x}:{k[0][1]:04x}", out)
            known = cur
            if any(k[0] == UBOOT_ID for k in cur):
                uboot_seen = True
                log("UBOOT 4c4a:2342 present -> ready for flash/reset", out)
                break
        time.sleep(0.02)

    if not uboot_seen:
        log("timeout: UBOOT 4c4a:2342 not observed", out)
    if out:
        out.close()
    return 0 if uboot_seen else 2


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit(3)
