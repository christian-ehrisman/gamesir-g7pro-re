#!/usr/bin/env python3
"""Dump the controller's whole 24C64 EEPROM over CDC `eedump` and diff it against the backup.

  probes/g7_eedump.py [OUT.bin] [--port P]

Read-only. 128-byte chunks, each retried until all 8 lines came back (the first command of a
session can be flaky, notes/11). Prints the changed ranges vs the backup and whether any lie
outside the areas custom firmware may write (AGENTS.md EEPROM rule). stdlib only.
"""
import os, re, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from g7_cfg_push import Port, open_port  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
BACKUP = os.path.join(HERE, "../binaries/g7pro-official/backups/controller-eeprom-24c64-20261221.bin")
ALLOWED = [(0x0C00, 0x1600), (0x1C00, 0x1F00), (0x1F00, 0x2000)]
SIZE, CH = 0x2000, 0x80
LINE = re.compile(r"ee ([0-9a-f]{4}): ((?:[0-9a-f]{2} ?)+)")


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    port_arg = sys.argv[sys.argv.index("--port") + 1] if "--port" in sys.argv else None
    out = args[0] if args else None
    port = Port(open_port(port_arg))
    for _ in port.lines(0.3):
        pass
    img = bytearray(SIZE)
    for base in range(0, SIZE, CH):
        for attempt in range(5):
            got = {}
            port.send(f"eedump {base:x} {CH:x}")
            for line in port.lines(1.5):
                m = LINE.search(line)
                if m:
                    got[int(m.group(1), 16)] = bytes.fromhex(m.group(2).replace(" ", ""))
                if all(a in got for a in range(base, base + CH, 16)):
                    break
            if all(a in got and len(got[a]) == 16 for a in range(base, base + CH, 16)):
                for a in range(base, base + CH, 16):
                    img[a:a + 16] = got[a]
                break
            time.sleep(0.2)
        else:
            sys.exit(f"chunk 0x{base:04x}: no complete read after 5 tries")
    if out:
        open(out, "wb").write(img)
    bak = open(BACKUP, "rb").read()
    diff = [i for i in range(SIZE) if img[i] != bak[i]]
    ranges = []
    for i in diff:
        if ranges and i <= ranges[-1][1] + 16:
            ranges[-1][1] = i
        else:
            ranges.append([i, i])
    outside = [i for i in diff if not any(lo <= i < hi for lo, hi in ALLOWED)]
    print(f"{len(diff)} bytes differ from the backup in {len(ranges)} ranges:",
          ", ".join(f"0x{a:04x}-0x{b:04x}" for a, b in ranges))
    print("outside the allowed areas:", "NONE" if not outside else
          ", ".join(f"0x{i:04x}" for i in outside[:32]))
    sys.exit(1 if outside else 0)


if __name__ == "__main__":
    main()
