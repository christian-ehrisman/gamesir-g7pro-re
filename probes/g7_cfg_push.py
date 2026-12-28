#!/usr/bin/env python3
"""Push a workbench config blob to the G7 Pro over CDC (notes/18).

Usage:
  probes/g7_cfg_push.py <blob.bin> [--apply | --commit] [--port P]
  probes/g7_cfg_push.py --cmd 'cfg' [--cmd 'cfg read 0' ...]

Sends `cfg begin/w/end`, waits for each ack, then `cfg apply` (RAM preview)
or `cfg commit` (guarded EEPROM write + read-back).  stdlib only.
"""
import argparse
import glob
import os
import re
import select
import sys
import termios
import time


def open_port(p):
    p = p or (sorted(glob.glob("/dev/cu.usbmodemG7PRO*")) or [None])[0]   # never the Pico
    if not p:
        sys.exit("no /dev/cu.usbmodemG7PRO* controller port (use --port)")
    fd = os.open(p, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    try:
        a = termios.tcgetattr(fd)
        a[0] = a[1] = a[3] = 0
        a[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
        termios.tcsetattr(fd, termios.TCSANOW, a)
    except Exception:
        pass
    return fd


class Port:
    def __init__(self, fd):
        self.fd, self.buf = fd, b""

    def lines(self, timeout):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            if b"\n" in self.buf:
                line, self.buf = self.buf.split(b"\n", 1)
                yield line.decode(errors="replace").rstrip("\r")
                continue
            r, _, _ = select.select([self.fd], [], [], 0.05)
            if r:
                try:
                    self.buf += os.read(self.fd, 4096)
                except BlockingIOError:
                    pass

    def send(self, s):
        os.write(self.fd, s.encode() + b"\r\n")

    def ask(self, cmd, pattern, timeout=3.0, echo=True):
        self.send(cmd)
        rx = re.compile(pattern)
        for line in self.lines(timeout):
            if "cfg:" in line and echo:
                print("  <", line.strip())
            m = rx.search(line)
            if m:
                return m
            if "cfg: err" in line or "FAILED" in line:
                sys.exit(f"device error on `{cmd[:40]}`: {line.strip()}")
        sys.exit(f"timeout waiting for /{pattern}/ after `{cmd[:40]}`")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("blob", nargs="?")
    ap.add_argument("--apply", action="store_true")
    ap.add_argument("--commit", action="store_true")
    ap.add_argument("--cmd", action="append", default=[])
    ap.add_argument("--port")
    a = ap.parse_args()
    port = Port(open_port(a.port))
    for _ in port.lines(0.3):          # drain the boot/log backlog
        pass
    if a.blob:
        data = open(a.blob, "rb").read()
        port.ask(f"cfg begin {len(data)}", r"cfg: begin \d+")
        for off in range(0, len(data), 48):
            port.ask(f"cfg w {off} {data[off:off + 48].hex()}", rf"cfg: ok {off}\b", echo=False)
        m = port.ask("cfg end", r"cfg: staged len=(\d+) crc=([0-9a-f]+) rc=(-?\d+)")
        if int(m.group(3)) <= 0:
            sys.exit(f"device rejected the blob (rc={m.group(3)})")
        if a.commit:
            port.ask("cfg commit", r"cfg: commit ok .*", timeout=20)
        elif a.apply:
            port.ask("cfg apply", r"cfg: preview len=")
    for c in a.cmd:
        port.send(c)
        for line in port.lines(1.0):
            print("  <", line.strip())


if __name__ == "__main__":
    main()
