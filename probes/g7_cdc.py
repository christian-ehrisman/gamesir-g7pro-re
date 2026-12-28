#!/usr/bin/env python3
"""Read/write the G7 Pro Stage-1 CDC debug port (stdlib only).

Usage:
  probes/g7_cdc.py [--port /dev/cu.usbmodemG7PRO0000011] [--seconds 10]
                   [--send "help" ...] [--tickle 0.5] [--out file]

Opening the port drains the on-device log ring.  Each received line is
printed live (and optionally saved) with a host timestamp.  `--tickle`
writes an empty command line at that interval, which keeps macOS polling
the bulk-IN endpoint even when no command traffic is being sent.
"""
import argparse
import glob
import os
import select
import sys
import termios
import time


def pick_port(explicit):
    if explicit:
        return explicit
    # only the controller: a Pico flasher (usbmodem11xx) may be attached too
    c = sorted(glob.glob("/dev/cu.usbmodemG7PRO*"))
    if not c:
        sys.exit("no /dev/cu.usbmodemG7PRO* controller port found (use --port)")
    return c[0]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port")
    ap.add_argument("--seconds", type=float, default=10.0)
    ap.add_argument("--send", action="append", default=[])
    ap.add_argument("--tickle", type=float, default=0.0)
    ap.add_argument("--out")
    args = ap.parse_args()

    port = pick_port(args.port)
    fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    try:
        attrs = termios.tcgetattr(fd)
        attrs[0] = 0                                   # iflag
        attrs[1] = 0                                   # oflag
        attrs[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
        attrs[3] = 0                                   # lflag
        attrs[6][termios.VMIN] = 0
        attrs[6][termios.VTIME] = 0
        termios.tcsetattr(fd, termios.TCSANOW, attrs)
    except Exception as e:                              # best effort
        print(f"# termios: {e}", file=sys.stderr)

    # Some macOS builds reject TCSETS on CDC without DTR; keep draining.
    out = open(args.out, "w") if args.out else None
    sends = list(args.send)
    t0 = time.monotonic()
    next_send = 0.25
    next_tickle = 0.1
    buf = b""
    while True:
        now = time.monotonic() - t0
        if now >= args.seconds:
            break
        if sends and now >= next_send:
            msg = sends.pop(0)
            os.write(fd, msg.encode() + b"\r\n")
            print(f"# -> {msg}")
            next_send = now + 0.25
        if args.tickle > 0 and now >= next_tickle:
            next_tickle = now + args.tickle
            try:
                os.write(fd, b"\r\n")
            except OSError:
                pass
        r, _, _ = select.select([fd], [], [], 0.1)
        if not r:
            continue
        try:
            data = os.read(fd, 4096)
        except BlockingIOError:
            continue
        if not data:
            continue
        buf += data
        while b"\n" in buf:
            line, buf = buf.split(b"\n", 1)
            s = line.rstrip(b"\r").decode("utf-8", "replace")
            # Echoed command input from the CDC OUT endpoint appears here.
            print(f"{time.monotonic()-t0:7.3f} {s}", flush=True)
            if out:
                out.write(s + "\n")
                out.flush()
    if buf:
        s = buf.rstrip(b"\r").decode("utf-8", "replace")
        print(f"{time.monotonic()-t0:7.3f} {s}")
        if out:
            out.write(s + "\n")
    if out:
        out.close()
    os.close(fd)


if __name__ == "__main__":
    main()
