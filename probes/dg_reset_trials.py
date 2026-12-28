#!/usr/bin/env python3
"""Automated link-loss / reconnect trials (stdlib only, no hands needed).

Each trial resets the dongle over its CDC (`reset`: a plain chip reset into
our firmware). Its radio goes silent at once, as on an unplug, and it boots
again (~0.5 s). The probe times, on the Mac's clock:
  detect     reset -> controller `bt: link down`
  pages      controller `bt: page start src=.. rc=..` after the drop (sources:
             L lost link, G after a failed page, R fallback, X tx-stall,
             C btconn, I init; T = the old SDK handler)
  link up    reset -> controller `bt: ev S 05` (connection starting)
  input      reset -> dongle's first `bt rx #` (first report)
Controller lines need the logging build (`bt: ev ...`, `bt: page start ...`);
with the trace build the `hci: ..` lines and link events (`ev L`) are listed
too, so a link that dies right after connecting shows what preceded it.

Dongle safety: its crash-loop guard counts every boot and clears after 10 s
up (DG_STABLE_MS); 3 boots in a row enter its bootloader, never wanted on the
Mac. Its log ring survives a reset, so old lines can follow a reset. A reset
is only sent when, in the dongle's current boot, its `boot: ...` line was
followed by `guard: ... cleared` (for the boot already running when the probe
starts: a fresh `usb` reply showing >= 12 s up). A boot line saying the guard
count is not 1 stops the probe. Only `reset`, `usb` and empty lines are ever
sent to the dongle; never `boot` or `crash`.

Usage: probes/dg_reset_trials.py [--trials 5] [--out file]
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
GUARD_SAFE_S = 12.0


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


class Port:
    def __init__(self, name, path):
        self.name, self.path, self.fd, self.buf = name, path, None, b""
        self.boot = 0                 # dongle: incremented on every reopen

    def open(self):
        self.fd = open_raw(self.path)
        self.buf = b""
        self.boot += 1

    def close(self):
        if self.fd is not None:
            try:
                os.close(self.fd)
            except OSError:
                pass
        self.fd = None

    def send(self, cmd):
        if self.fd is not None:
            try:
                os.write(self.fd, cmd.encode() + b"\r\n")
            except OSError:
                pass


class Session:
    def __init__(self, out):
        self.lines = []               # (host_t, port name, boot, dev_t, text)
        self.out = out
        self.next_tickle = 0.0

    def pump(self, ports, timeout=0.01):
        """Read whatever is there; returns False if a port vanished."""
        ok = True
        if time.time() >= self.next_tickle:
            # an empty line keeps macOS reading the CDC IN endpoint (else the
            # controller's lines wait until the next command); no-op on both
            self.next_tickle = time.time() + 0.25
            for p in ports:
                p.send("")
        fds = {p.fd: p for p in ports if p.fd is not None}
        if not fds:
            time.sleep(timeout)
            return ok
        r, _, _ = select.select(list(fds), [], [], timeout)
        for fd in r:
            p = fds[fd]
            try:
                data = os.read(fd, 4096)
            except BlockingIOError:
                continue
            except OSError:
                p.close()
                ok = False
                continue
            if not data:
                continue
            p.buf += data
            while b"\n" in p.buf:
                raw, p.buf = p.buf.split(b"\n", 1)
                text = raw.rstrip(b"\r").decode("utf-8", "replace")
                if not text.strip():
                    continue
                now = time.time()
                m = LINE_RE.match(text)
                dev_t = float(m.group(1)) if m else None
                self.lines.append((now, p.name, p.boot, dev_t, text))
                if self.out:
                    self.out.write(f"{now:.3f} {p.name}{p.boot} {text}\n")
                    self.out.flush()
        return ok

    def wait_for(self, ports, pred, seconds):
        t_end = time.time() + seconds
        while time.time() < t_end:
            self.pump(ports, 0.02)
            hit = pred()
            if hit:
                return hit
        return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--trials", type=int, default=5)
    ap.add_argument("--out")
    args = ap.parse_args()

    ctl_paths = sorted(glob.glob("/dev/cu.usbmodemG7PRO*"))
    dpath = dongle_port()
    if not ctl_paths or not dpath:
        sys.exit("need the controller (/dev/cu.usbmodemG7PRO*) and the dongle on USB")
    ctl, dgl = Port("CTL", ctl_paths[0]), Port("DGL", dpath)
    ctl.open()
    dgl.open()
    out = open(args.out, "w") if args.out else None
    S = Session(out)
    results = []

    def dongle_uptime():
        """Dongle's own clock from a fresh live line (sends `usb`)."""
        n0 = len(S.lines)
        dgl.send("usb")
        got = S.wait_for([ctl, dgl], lambda: next(
            (l for l in S.lines[n0:] if l[1] == "DGL" and l[3] is not None), None), 3.0)
        return got[3] if got else None

    resets_sent = [0]
    guard_abort = [None]

    def guard_clear():
        cur = dgl.boot
        seen_boot = cleared = False
        for l in S.lines:
            if l[1] != "DGL" or l[2] != cur:
                continue
            if "boot: G7 Pro receiver" in l[4]:
                seen_boot, cleared = True, False
                m = re.search(r"boot (\d+) of the crash-loop guard", l[4])
                if m and m.group(1) != "1":
                    guard_abort[0] = l[4]
            elif seen_boot and "guard:" in l[4] and "cleared" in l[4]:
                cleared = True
        if guard_abort[0]:
            return False
        if resets_sent[0] == 0 and not seen_boot:
            up = dongle_uptime()            # the boot that was running already
            return up is not None and up >= GUARD_SAFE_S
        return seen_boot and cleared

    def ctl_connected():
        n0 = len(S.lines)
        ctl.send("bt")
        got = S.wait_for([ctl, dgl], lambda: next(
            (l for l in S.lines[n0:] if l[1] == "CTL" and "bt: ready=" in l[4]), None), 3.0)
        return bool(got and "conn=1" in got[4])

    for trial in range(1, args.trials + 1):
        # -- preconditions --
        t_wait = time.time() + 40
        while time.time() < t_wait and not guard_clear():
            S.wait_for([ctl, dgl], lambda: None, 1.0)
        if not guard_clear():
            print(f"trial {trial}: dongle guard not clear ({guard_abort[0] or 'no cleared line'}), stopping")
            break
        if not ctl_connected():
            S.wait_for([ctl, dgl], lambda: None, 10.0)
            if not ctl_connected():
                print(f"trial {trial}: controller not connected, stopping")
                break
        S.wait_for([ctl, dgl], lambda: None, 1.0)
        # -- reset the dongle --
        n0 = len(S.lines)
        t_reset = time.time()
        dgl.send("reset")
        resets_sent[0] += 1
        # its USB goes away: wait for that, then for it to come back
        gone = S.wait_for([ctl, dgl], lambda: (dgl.fd is None) or (not os.path.exists(dgl.path)), 5.0)
        if not gone:
            print(f"trial {trial}: the dongle did not reset (its USB stayed), stopping")
            break
        dgl.close()
        t_back = None
        t_end = time.time() + 30
        while time.time() < t_end and t_back is None:
            S.pump([ctl], 0.05)
            p = dgl.path if os.path.exists(dgl.path) else dongle_port()
            if p:
                try:
                    dgl.path = p
                    dgl.open()
                    t_back = time.time()
                    dgl.send("usb")
                except OSError:
                    pass
        cur_boot = dgl.boot
        # until the dongle logs its first report from the controller (+1.5 s)
        first_rx = S.wait_for([ctl, dgl], lambda: next(
            (l for l in S.lines[n0:] if l[1] == "DGL" and l[2] == cur_boot
             and re.search(r"bt rx #\d+ ", l[4])), None), 30.0)
        S.wait_for([ctl, dgl], lambda: None, 1.5)
        dgl.send("usb")
        S.wait_for([ctl, dgl], lambda: None, 0.5)

        # -- per-trial timing --
        tl = S.lines[n0:]
        ctl_offs = [h - d for h, n, b, d, t in tl if n == "CTL" and d is not None]
        dgl_offs = [h - d for h, n, b, d, t in tl if n == "DGL" and b == cur_boot and d is not None]
        oc = min(ctl_offs) if ctl_offs else None
        od = min(dgl_offs) if dgl_offs else None

        def ctl_t(pat, after=None):
            for h, n, b, d, t in tl:
                if n == "CTL" and d is not None and re.search(pat, t):
                    ht = d + oc
                    if after is None or ht >= after:
                        return ht, t
            return None, None

        r = {"trial": trial}
        t_down, _ = ctl_t(r"bt: link down")
        r["detect"] = (t_down - t_reset) if t_down else None
        r["pages"] = []
        for h, n, b, d, t in tl:
            if n == "CTL" and d is not None and "page start" in t and t_down and d + oc >= t_down - 0.05:
                m = re.search(r"src=(\S+) rc=(-?\d+)", t)
                r["pages"].append((d + oc - t_down, m.group(1) if m else "?", m.group(2) if m else "?"))
        keep = ("bt: ev ", "hci: ", "bt: link down", "bt: page ")
        r["events"] = [(d + oc - t_down, t.split(None, 1)[1] if len(t.split(None, 1)) > 1 else t)
                       for h, n, b, d, t in tl
                       if n == "CTL" and d is not None and any(k in t for k in keep)
                       and t_down and d + oc >= t_down - 0.05]
        t_up, _ = ctl_t(r"bt: ev S 05", after=t_down) if t_down else (None, None)
        r["link_up"] = (t_up - t_reset) if t_up else None
        rx_dev = first_rx[3] if first_rx else None
        r["input"] = (rx_dev + od - t_reset) if (rx_dev is not None and od is not None) else None
        rdy = next((d for h, n, b, d, t in tl if n == "DGL" and b == cur_boot and d is not None
                    and "bt: connectable" in t), None)
        r["dgl_ready"] = (rdy + od - t_reset) if (rdy is not None and od is not None) else None
        results.append(r)
        pg = " ".join(f"{dt:+.2f}s:{src}/{rc}" for dt, src, rc in r["pages"])
        fmt = lambda v: f"{v:6.2f}" if v is not None else "   n/a"
        print(f"trial {trial}: detect {fmt(r['detect'])}  dongle ready {fmt(r['dgl_ready'])}  "
              f"link up {fmt(r['link_up'])}  input {fmt(r['input'])}  pages {pg}", flush=True)
        for dt, ev in r["events"]:
            print(f"    {dt:+6.2f}s {ev}")

    def med(k):
        v = sorted(x[k] for x in results if x.get(k) is not None)
        return f"{v[len(v) // 2]:.2f}" if v else "n/a"
    if results:
        print(f"\nmedian of {len(results)}: detect {med('detect')}  link up {med('link_up')}  input {med('input')}")
    print("# times are seconds after the dongle reset; pages and events after the controller's link down")
    if out:
        out.close()
    ctl.close()
    dgl.close()


if __name__ == "__main__":
    main()
