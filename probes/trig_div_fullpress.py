#!/usr/bin/env python3
"""Compare trigger ADC clock dividers at full press (notes/30).

Runs CDC `trig bench div` (1000 conversions per trigger per divider 6/4/3/2)
again and again until two runs catch both triggers held down (every mean above
--min), then prints those runs and the largest mean difference from div 6 on
each trigger.  Forgiving: it simply waits (up to --wait s) for the press, so
the operator can start whenever they are ready.

usage: probes/trig_div_fullpress.py [--wait 90] [--min 900] [--runs 2]
"""
import argparse
import glob
import re
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CDC = ROOT / "probes" / "g7_cdc.py"
LINE = re.compile(r"trig bench div=(\d): (\d+) us/conv LT (-?\d+) \[(\d+)\.\.(\d+)\] "
                  r"RT (-?\d+) \[(\d+)\.\.(\d+)\]")


def bench(port):
    out = subprocess.run([sys.executable, str(CDC), "--port", port, "--seconds", "2",
                          "--send", "trig bench div"], capture_output=True, text=True).stdout
    rows = {}
    for m in LINE.finditer(out):
        d = int(m.group(1))
        rows[d] = dict(us=int(m.group(2)), lt=int(m.group(3)), lt_lo=int(m.group(4)),
                       lt_hi=int(m.group(5)), rt=int(m.group(6)), rt_lo=int(m.group(7)),
                       rt_hi=int(m.group(8)))
    return rows


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--wait", type=float, default=90.0)
    ap.add_argument("--min", type=int, default=900)
    ap.add_argument("--runs", type=int, default=2)
    a = ap.parse_args()
    ports = sorted(glob.glob("/dev/cu.usbmodemG7PRO*"))
    if not ports:
        sys.exit("no controller CDC port")
    t_end = time.time() + a.wait
    got = []
    tries = 0
    while time.time() < t_end and len(got) < a.runs:
        rows = bench(ports[0])
        tries += 1
        if len(rows) == 4 and all(r["lt"] >= a.min and r["rt"] >= a.min for r in rows.values()):
            got.append(rows)
    print(f"runs tried {tries}, with both triggers held: {len(got)}")
    if not got:
        sys.exit(1)
    for i, rows in enumerate(got):
        print(f"run {i + 1}")
        for d in (6, 4, 3, 2):
            r = rows[d]
            print(f"  div {d}: {r['us']:3d} us/conv  LT {r['lt']} [{r['lt_lo']}..{r['lt_hi']}]"
                  f"  RT {r['rt']} [{r['rt_lo']}..{r['rt_hi']}]")
        for d in (4, 3, 2):
            print(f"  div {d} - div 6: LT {rows[d]['lt'] - rows[6]['lt']:+d}"
                  f"  RT {rows[d]['rt'] - rows[6]['rt']:+d}")


if __name__ == "__main__":
    main()
