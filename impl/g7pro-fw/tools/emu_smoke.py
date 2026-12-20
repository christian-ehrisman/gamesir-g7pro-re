#!/usr/bin/env python3
"""Smoke-test the emulator firmware in pi32emu and assert live state.

Runs the emulator variant of the image with all keys released-injected dummy
words, parses the register summary and the requested memory dump, and checks:
  - emulator exit status 0 (halted at return address or step budget, no trap)
  - at least one IRQ was delivered
  - RTOS tick counter advanced
  - key scan ran, raw scan words match the injected --key1/--key2
  - debounced logical key mask is populated
  - PLED heartbeat matches the scan count formula (toggles every 100 scans)

Only the Python standard library is used.
"""
import argparse
import re
import subprocess
import sys


def nm_symbols(nm: str, elf: str) -> dict[str, int]:
    out = subprocess.check_output([nm, elf], text=True)
    syms: dict[str, int] = {}
    for line in out.splitlines():
        parts = line.split()
        if len(parts) >= 3 and parts[1] in "bBdDtTrRwWvVaA":
            try:
                syms[parts[2]] = int(parts[0], 16)
            except ValueError:
                pass
    return syms


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("elf")
    ap.add_argument("emulator")
    ap.add_argument("--nm", required=True)
    ap.add_argument("--steps", type=int, default=1_000_000)
    ap.add_argument("--key1", type=lambda s: int(s, 0), default=0x717FCFFF)
    ap.add_argument("--key2", type=lambda s: int(s, 0), default=0x3)
    ap.add_argument("--min-ticks", type=int, default=100)
    args = ap.parse_args()

    syms = nm_symbols(args.nm, args.elf)
    needed = [
        "xTickCount",
        "g7_key1_raw",
        "g7_key2_raw",
        "g7_key1_changed",
        "g7_key1_logical",
        "g7_key_scan_count",
        "g7_pled_state",
    ]
    missing = [s for s in needed if s not in syms]
    if missing:
        print(f"emu-test: missing symbols: {', '.join(missing)}", file=sys.stderr)
        return 1

    # Request each exported word separately so symbol layout/order cannot
    # break the smoke test.
    words = {
        "xTickCount": syms["xTickCount"],
        "g7_key1_raw": syms["g7_key1_raw"],
        "g7_key2_raw": syms["g7_key2_raw"],
        "g7_key1_changed": syms["g7_key1_changed"],
        "g7_key1_logical": syms["g7_key1_logical"],
        "g7_key_scan_count": syms["g7_key_scan_count"],
        "g7_pled_state": syms["g7_pled_state"],
    }

    cmd = [
        args.emulator,
        args.elf,
        "--steps", str(args.steps),
        "--grow",
        "--regs",
        "--key1", f"0x{args.key1:08x}",
        "--key2", f"0x{args.key2:x}",
    ]
    for addr in sorted(set(words.values())):
        cmd += ["--mem", f"0x{addr:x}:0x4"]
    proc = subprocess.run(cmd, text=True, stdout=subprocess.PIPE,
                          stderr=subprocess.STDOUT)
    out = proc.stdout
    if proc.returncode != 0:
        sys.stderr.write(out)
        print(f"emu-test: FAIL emulator exited {proc.returncode} (trap)",
              file=sys.stderr)
        return 1

    m = re.search(r"^\s*irqs\s+(\d+)", out, re.M)
    if not m:
        sys.stderr.write(out)
        print("emu-test: FAIL could not parse IRQ count", file=sys.stderr)
        return 1
    irqs = int(m.group(1))

    mem: dict[int, int] = {}
    for line in out.splitlines():
        mm = re.match(r"^\s*([0-9a-fA-F]{8})\s+((?:[0-9a-fA-F]{2}\s*)+)$", line)
        if not mm:
            continue
        addr = int(mm.group(1), 16)
        for i, b in enumerate(mm.group(2).split()):
            mem[addr + i] = int(b, 16)

    def u32(addr: int) -> int:
        if any((addr + i) not in mem for i in range(4)):
            raise KeyError(addr)
        return sum(mem[addr + i] << (8 * i) for i in range(4))

    try:
        ticks = u32(words["xTickCount"])
        key1_raw = u32(words["g7_key1_raw"])
        key2_raw = u32(words["g7_key2_raw"])
        key1_changed = u32(words["g7_key1_changed"])
        key1_logical = u32(words["g7_key1_logical"])
        scans = u32(words["g7_key_scan_count"])
        pled = u32(words["g7_pled_state"])
    except KeyError as e:
        sys.stderr.write(out)
        print(f"emu-test: FAIL missing memory dump at {e}", file=sys.stderr)
        return 1

    expected_pled = 1 if (scans // 100) % 2 == 0 else 0
    checks = [
        ("irqs > 0", irqs > 0, irqs),
        (f"xTickCount >= {args.min_ticks}", ticks >= args.min_ticks, ticks),
        ("key1_raw matches --key1", key1_raw == args.key1, hex(key1_raw)),
        ("key2_raw matches --key2", key2_raw == args.key2, hex(key2_raw)),
        ("key scan ran", scans > 0, scans),
        ("debounced logical mask non-zero", key1_logical != 0, hex(key1_logical)),
        ("PLED heartbeat", pled == expected_pled, f"{pled} (want {expected_pled})"),
    ]
    failed = [c for c in checks if not c[1]]
    for name, ok, val in checks:
        print(f"  {'ok  ' if ok else 'FAIL'} {name}: {val}")
    print(f"emu-test: {'PASS' if not failed else 'FAIL'} "
          f"(ticks={ticks}, irqs={irqs}, scans={scans}, "
          f"key1_changed={key1_changed})")
    return 0 if not failed else 1


if __name__ == "__main__":
    sys.exit(main())
