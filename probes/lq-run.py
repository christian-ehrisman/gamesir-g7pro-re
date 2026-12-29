# /// script
# requires-python = ">=3.10"
# ///
"""Link-quality run for the controller-dongle Bluetooth link (notes/28, HYPOTHESES #38).

Resets the firmware's `lq` counters, turns on the per-second monitor, speaks each
phase aloud (macOS `say`) so the person holding the controller needs no screen,
tags every `lq N:` line with its phase, and prints per-phase totals.

    uv run probes/lq-run.py                       # 60 s clear, 60 s blocked, 30 s clear
    uv run probes/lq-run.py --phases clear:30,blocked:30
Output: probes/out/lq-YYYYMMDD-HHMMSS.csv
"""
import argparse
import csv
import glob
import os
import re
import select
import subprocess
import sys
import termios
import time

SAY = {
    "clear": "Line of sight. Keep circling the right stick and tapping A.",
    "blocked": "Now block it. Put your body between the controller and the receiver. Keep circling and tapping.",
}


class Port:
    def __init__(self):
        c = sorted(glob.glob("/dev/cu.usbmodemG7PRO*"))
        if not c:
            sys.exit("no /dev/cu.usbmodemG7PRO*: is the controller on USB in custom firmware?")
        self.fd = os.open(c[0], os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        a = termios.tcgetattr(self.fd)
        a[0] = a[1] = a[3] = 0
        a[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
        a[6][termios.VMIN] = a[6][termios.VTIME] = 0
        termios.tcsetattr(self.fd, termios.TCSANOW, a)
        self.buf = b""

    def cmd(self, text):
        os.write(self.fd, text.encode() + b"\n")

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


MON = re.compile(r"lq (\d+): rep (\d+) slow (\d+) dmax (\d+) lost (\d+) rssi (-?\d+)/(-?\d+) up (\d) downs (\d+)")


def say(text):
    print(f"\n>>> {text}\n", flush=True)
    subprocess.Popen(["say", text], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--phases", default="clear:60,blocked:60,clear:30")
    ap.add_argument("--lead", type=int, default=10, help="seconds to get ready before the first phase")
    args = ap.parse_args()
    phases = [(n, int(s)) for n, s in (p.split(":") for p in args.phases.split(","))]
    total = sum(s for _, s in phases)

    p = Port()
    for _ in p.lines(0.3):
        pass
    say(f"Link test starts in {args.lead} seconds. Pick up the controller.")
    time.sleep(args.lead)
    p.cmd("lq reset")
    time.sleep(0.2)
    p.cmd(f"lq mon {total + 2}")

    os.makedirs("probes/out", exist_ok=True)
    out = time.strftime("probes/out/lq-%Y%m%d-%H%M%S.csv")
    rows = []
    t0 = time.monotonic()
    bounds, acc = [], 0
    for name, secs in phases:
        bounds.append((acc, acc + secs, name))
        acc += secs
    current = None
    for line in p.lines(total + 4):
        el = time.monotonic() - t0
        phase = next((n for a, b, n in bounds if a <= el < b), "end")
        if phase != current and phase != "end":
            current = phase
            say(SAY.get(phase, phase))
        m = MON.search(line)
        if m:
            v = [int(x) for x in m.groups()]
            rows.append([phase] + v)
            print(f"{phase:8} {line[line.index('lq '):]}", flush=True)
        elif "lq:" in line or "link down" in line:
            print(line, flush=True)
    say("Done. Thank you.")
    p.cmd("lq")
    for line in p.lines(1.5):
        if "lq:" in line:
            print(line)

    with open(out, "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["phase", "t", "reports", "slow", "dmax_ms", "lost_taps", "rssi_min", "rssi_avg", "up", "downs"])
        w.writerows(rows)
    print(f"\nsaved {out}\n")
    print(f"{'phase':8} {'secs':>4} {'reports':>7} {'slow>=50ms':>10} {'worst ms':>8} {'lost taps':>9} "
          f"{'rssi min':>8} {'rssi avg':>8} {'down s':>6} {'drops':>5}")
    seen = []
    for name, _ in phases:
        if name not in seen:
            seen.append(name)
    for name in seen:
        r = [x for x in rows if x[0] == name]
        if not r:
            continue
        rs = [x for x in r if x[7] != 0 or x[6] != 0]
        print(f"{name:8} {len(r):4d} {sum(x[2] for x in r):7d} {sum(x[3] for x in r):10d} "
              f"{max(x[4] for x in r):8d} {sum(x[5] for x in r):9d} "
              f"{min((x[6] for x in rs), default=0):8d} "
              f"{(sum(x[7] for x in rs) // len(rs)) if rs else 0:8d} "
              f"{sum(1 for x in r if x[8] == 0):6d} {sum(x[9] for x in r):5d}")


if __name__ == "__main__":
    main()
