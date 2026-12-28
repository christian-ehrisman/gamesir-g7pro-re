# /// script
# dependencies = ["pyserial"]
# ///
"""Read-only full-flash dump of the G7 Pro DONGLE through the Pico (CDC1 protocol).
Sends only `info` and `read`. Usage: uv run probes/dongle_dump.py <port> <out.bin> [start] [len]"""
import hashlib, sys, zlib, serial

port, out = sys.argv[1:3]
start = int(sys.argv[3], 0) if len(sys.argv) > 3 else 0
size = int(sys.argv[4], 0) if len(sys.argv) > 4 else 0x80000
STEP = 0x8000
with serial.Serial(port, 115200, timeout=15) as s:
    s.reset_input_buffer()

    def cmd(c):
        s.write(c.encode() + b"\n")
        return s.readline().decode().strip()

    info = cmd("info")
    print(info)
    if info != "OK key=4317 type=3 id=856013":
        sys.exit("not the known dongle; stopping")
    buf = bytearray()
    for a in range(start, start + size, STEP):
        n = min(STEP, start + size - a)
        for _ in range(3):
            r = cmd(f"read 0x{a:X} {n}")
            if r != f"DATA {n}":
                sys.exit(f"read 0x{a:X}: {r!r}")
            d = s.read(n)
            if len(d) != n:
                sys.exit(f"short read at 0x{a:X}: {len(d)}")
            e = s.readline().strip().decode()
            if e == "END %08X" % zlib.crc32(d):
                break
            print(f"retry 0x{a:X}: {e}")
        else:
            sys.exit("CRC failed 3 times")
        buf += d
with open(out, "xb") as f:
    f.write(buf)
print(out, len(buf), hashlib.sha256(buf).hexdigest())
