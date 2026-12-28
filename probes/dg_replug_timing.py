#!/usr/bin/env python3
"""Dongle unplug/replug timing: link-loss detection and reconnect (stdlib only).

Follows the controller CDC (`bt: link down`, `bt: page ended ...`) and the
dongle's USB serial port (found by USB product name, so a Pico on the same Mac
is never touched). When the dongle returns, its boot log is drained (its
timestamps count from its own power-up). Ends 3 s after the dongle logs its
first report from the controller, or after --seconds.

Summary (host clock = this Mac; device clocks mapped with the smallest
host-minus-device offset seen on live lines):
  detect          controller `bt: link down` after the dongle's port vanished
  plug -> ready   dongle power-up -> `bt: connectable`
  ready -> link   `bt: connectable` -> first status event 5 (link up)
  ready -> input  `bt: connectable` -> first `bt rx #` (first report)
  plug -> input   dongle power-up -> first report

Usage: probes/dg_replug_timing.py [--seconds 300] [--out file]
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

DONGLE_NAME = "G7 Pro receiver"
LINE_RE = re.compile(r"^\s*(\d+\.\d{3})\s+(.*)$")


def dongle_port():
    out = subprocess.run(["ioreg", "-r", "-n", DONGLE_NAME, "-l", "-w0"],
                         capture_output=True, text=True).stdout
    m = re.search(r'"IOCalloutDevice" = "([^"]+)"', out)
    return m.group(1) if m else None


def open_raw(path):
    fd = os.open(path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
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
    ap.add_argument("--seconds", type=float, default=300.0)
    ap.add_argument("--out")
    args = ap.parse_args()

    ctl_paths = sorted(glob.glob("/dev/cu.usbmodemG7PRO*"))
    if not ctl_paths:
        sys.exit("no controller port (/dev/cu.usbmodemG7PRO*)")
    dpath = dongle_port()
    if not dpath:
        sys.exit(f'no "{DONGLE_NAME}" serial port: plug the dongle in first')
    ctl = open_raw(ctl_paths[0])
    out = open(args.out, "w") if args.out else None

    lines = []          # (host_t, src, dev_t or None, text)
    bufs = {}
    dfd = None
    t_gone = t_back = t_first_rx = None
    t0 = time.time()
    next_tickle = next_poll = next_ioreg = 0.0
    queries_sent = False

    def note(src, text, host_t=None):
        host_t = time.time() if host_t is None else host_t
        m = LINE_RE.match(text)
        dev_t = float(m.group(1)) if m else None
        lines.append((host_t, src, dev_t, text))
        msg = f"{host_t - t0:8.3f} {src} {text}"
        if out:
            out.write(msg + "\n")
            out.flush()
        return dev_t, msg

    print(f"# controller {ctl_paths[0]}, dongle {dpath}: unplug the dongle when ready", flush=True)
    while time.time() - t0 < args.seconds:
        now = time.time()
        if now >= next_poll:
            next_poll = now + 0.02
            if t_gone is None:
                if not os.path.exists(dpath):
                    t_gone = now
                    print(f"{now - t0:8.3f} # dongle port gone", flush=True)
            elif dfd is None:
                p = dpath if os.path.exists(dpath) else None
                if p is None and now >= next_ioreg:
                    next_ioreg = now + 0.25
                    p = dongle_port()
                if p:
                    if t_back is None:
                        t_back = now
                        print(f"{now - t0:8.3f} # dongle port back ({p})", flush=True)
                    try:
                        dfd = open_raw(p)
                        dpath = p
                        bufs[dfd] = b""
                    except OSError:
                        pass
        if now >= next_tickle:
            next_tickle = now + 0.25
            for fd in (ctl, dfd):
                if fd is not None:
                    try:
                        os.write(fd, b"\r\n")
                    except OSError:
                        pass
        fds = [ctl] + ([dfd] if dfd is not None else [])
        r, _, _ = select.select(fds, [], [], 0.01)
        for fd in r:
            try:
                data = os.read(fd, 4096)
            except BlockingIOError:
                continue
            except OSError:
                if fd == dfd:
                    os.close(dfd)
                    dfd = None
                    continue
                raise
            if not data:
                continue
            bufs[fd] = bufs.get(fd, b"") + data
            while b"\n" in bufs[fd]:
                raw, bufs[fd] = bufs[fd].split(b"\n", 1)
                text = raw.rstrip(b"\r").decode("utf-8", "replace")
                if not text.strip():
                    continue
                src = "CTL" if fd == ctl else "DGL"
                _, msg = note(src, text)
                if src == "CTL" and re.search(r"link down|page ended|btconn|bthost|bt: ready", text):
                    print(msg, flush=True)
                if src == "DGL" and re.search(r"connectable|status event 5|bt rx #1 |usb|lk: start", text):
                    print(msg, flush=True)
                if src == "DGL" and t_first_rx is None and re.search(r"bt rx #\d+ ", text):
                    t_first_rx = time.time()
        if t_first_rx and not queries_sent and time.time() - t_first_rx > 1.0:
            queries_sent = True
            for fd, cmd in ((ctl, b"bthost\r\n"), (ctl, b"bt\r\n"), (dfd, b"usb\r\n")):
                if fd is not None:
                    try:
                        os.write(fd, cmd)
                    except OSError:
                        pass
        if t_first_rx and time.time() - t_first_rx > 3.0:
            break

    # ---- summary ----
    def offset(src):
        offs = [h - d for h, s, d, _ in lines if s == src and d is not None]
        return min(offs) if offs else None

    def first(src, pat, after=None):
        for h, s, d, t in lines:
            if s == src and re.search(pat, t) and (after is None or h >= after):
                return h, d
        return None, None

    print("\n# ---- summary ----")
    oc, od = offset("CTL"), offset("DGL")
    h_down, d_down = first("CTL", r"bt: link down")
    if t_gone and d_down is not None and oc is not None:
        print(f"detect: controller link down {d_down + oc - t_gone:6.3f} s after the dongle port vanished"
              f" (host receive: {h_down - t_gone:6.3f} s)")
    for h, s, d, t in lines:
        if s == "CTL" and "page ended" in t:
            print(f"controller: {t.split(' ', 1)[-1].strip()}")
    _, d_ready = first("DGL", r"bt: connectable")
    _, d_link = first("DGL", r"status event 5 ")
    _, d_rx = first("DGL", r"bt rx #\d+ ")
    if d_ready is not None:
        print(f"dongle: plug -> ready (connectable)   {d_ready:6.3f} s")
    if d_ready is not None and d_link is not None:
        print(f"dongle: ready -> link up (event 5)     {d_link - d_ready:6.3f} s")
    if d_ready is not None and d_rx is not None:
        print(f"dongle: ready -> first report          {d_rx - d_ready:6.3f} s")
    if d_rx is not None:
        print(f"dongle: plug -> first report           {d_rx:6.3f} s")
    if od is not None and t_gone:
        print(f"unplugged for ~{od - t_gone:6.3f} s (dongle power-up mapped to the Mac clock)")
        if t_back:
            print(f"dongle USB serial port back {t_back - od:6.3f} s after power-up")
    if out:
        out.close()


if __name__ == "__main__":
    main()
