#!/usr/bin/env -S uv run -q
# /// script
# dependencies = ["pyserial"]
# ///
"""G7 Pro DONGLE flasher over the Pico (tools/pico-br23-flasher, its data port).

  dg.py info                    chip identity (must be the dongle)
  dg.py enter                   get the dongle back into the ROM bootloader (it must
                                reset while the Pico keys: loader idle, timed reset, replug)
  dg.py guard-test              writes outside slot B must be refused; one sector is
                                rewritten with its own data and read back
  dg.py write SLOT.bin          write slot B [0x40000, 0x7D000): changed sectors only,
                                then read back and compare all of it
  dg.py restore                 the same, from the stock backup
  dg.py check                   everything outside slot B equals the stock backup
  dg.py run                     leave the bootloader, start the installed firmware
  dg.py log                     the custom firmware's log ring and boot record, left in
                                RAM by its last run (ROM bootloader only, as `ram`)
  dg.py ram ADDR LEN OUT        read RAM (ROM bootloader only: before any flash command)

The Pico firmware itself refuses writes outside slot B, by flash ID.
"""
import hashlib, os, struct, sys, time, zlib
import serial
from serial.tools import list_ports

HERE = os.path.dirname(os.path.abspath(__file__))
STOCK = os.path.join(HERE, "../../binaries/g7pro-official/backups/dongle-v157-full-flash-20261223.bin")
STOCK_SHA = "09b62db17f1bdd3e9eb532f501417ab665e9564bef424393cb4b98e788ce6cb0"
IDENT = "OK key=4317 type=3 id=856013"
LO, HI, SEC, SIZE = 0x40000, 0x7D000, 0x1000, 0x80000
KEEP = range(0x79000, 0x7C000, SEC)     # our VM and BTIF (pack.py): the pairing


def die(m):
    sys.exit("error: " + m)


def stock():
    d = open(STOCK, "rb").read()
    if hashlib.sha256(d).hexdigest() != STOCK_SHA:
        die("the stock backup's hash is wrong")
    return d


class Pico:
    def __init__(self, wait=15):
        end = time.time() + wait
        while True:
            for p in sorted(x.device for x in list_ports.comports() if x.vid == 0x2E8A):
                try:
                    s = serial.Serial(p, 115200, timeout=1.0, write_timeout=5)
                    s.reset_input_buffer()
                    s.write(b"ping\n")
                    if s.readline().strip() == b"PONG":
                        self.s = s
                        s.timeout = 20
                        return
                    s.close()
                except (OSError, serial.SerialException):
                    pass
            if time.time() > end:
                die("no Pico data port")
            time.sleep(0.3)

    def cmd(self, line, payload=b""):
        self.s.write(line.encode() + b"\n" + payload)
        r = self.s.readline().decode(errors="replace").strip()
        if not r:
            die(f"no answer to {line!r}")
        return r

    def uboot(self):
        return "uboot=1" in self.cmd("status")

    def data(self, line, n):
        for _ in range(3):
            r = self.cmd(line)
            if r != f"DATA {n}":
                die(f"{line}: {r}")
            d = self.s.read(n)
            if self.s.readline().strip().decode() == "END %08X" % zlib.crc32(d):
                return d
        die(f"{line}: CRC failed three times")

    def read(self, a, n):
        return b"".join(self.data(f"read 0x{x:X} {min(0x8000, a + n - x)}", min(0x8000, a + n - x))
                        for x in range(a, a + n, 0x8000))

    def ident(self):
        r = self.cmd("info")
        if r != IDENT:
            die(f"not the G7 Pro dongle in its bootloader: {r}")

    def wsec(self, a, d):
        return self.cmd(f"wsec 0x{a:X} {zlib.crc32(d):08X}", d)


def enter(timeout=150):
    p = Pico()
    if p.uboot():
        return p
    p.s.close()
    end = time.time() + timeout
    while time.time() < end:
        time.sleep(1)
        try:
            p = Pico(5)
            if p.uboot():
                return p
            p.s.close()
        except (OSError, serial.SerialException):
            pass
    die("the dongle did not come up in the bootloader")


def write(p, img, keep=False):
    if len(img) != HI - LO:
        die(f"slot image must be {HI - LO} bytes, is {len(img)}")
    p.ident()
    cur = p.read(LO, HI - LO)
    if keep and cur != stock()[LO:HI]:
        img = bytearray(img)
        for x in KEEP:
            img[x - LO:x - LO + SEC] = cur[x - LO:x - LO + SEC]
        img = bytes(img)
        print("keeping the settings and pairing areas")
    # The slot's directory sector goes last: an interrupted write leaves no valid slot
    # header, never a valid header over a half-written app.
    todo = [o for o in range(0, HI - LO, SEC) if cur[o:o + SEC] != img[o:o + SEC]]
    if todo:
        todo = [o for o in todo if o] + [0]
        blank = b"\xff" * SEC
        if p.wsec(LO, blank) != "OK":
            die("could not clear the slot header")
    for i, o in enumerate(todo):
        r = p.wsec(LO + o, img[o:o + SEC])
        if r != "OK":
            r = p.wsec(LO + o, img[o:o + SEC])
        if r != "OK":
            die(f"write 0x{LO + o:X}: {r}")
    if p.read(LO, HI - LO) != img:
        die("read-back differs from the image")
    print(f"slot B: {len(todo)} sectors written, all of it read back and equal")


def ram(p, at, n):
    return b"".join(p.data(f"memr 0x{x:X} {min(4096, at + n - x)}", min(4096, at + n - x))
                    for x in range(at, at + n, 4096))


def main(a):
    c = a[0] if a else ""
    if c == "info":
        p = Pico(); print(p.cmd("info"))
    elif c == "enter":
        enter(); print("in the bootloader")
    elif c == "guard-test":
        p = enter(); p.ident(); s = stock()
        for x in (0x0, 0x1000, 0x2000, 0x3F000, 0x7D000, 0x7E000, 0x7F000, 0x86000, 0xC0000, 0xFB000, 0x40100):
            r = p.wsec(x, b"\xff" * SEC)
            print(f"  0x{x:05X}: {r}")
            if r != "ERR range":
                die("the guard let it through")
        x = 0x7C000
        was = p.read(x, SEC)
        if was != s[x:x + SEC]:
            die("the test sector is not stock")
        print("  rewrite 0x7C000 with its own data:", p.wsec(x, was))
        if p.read(0, SIZE) != s:
            die("the flash no longer equals the backup")
        print("whole flash still equals the backup")
    elif c in ("write", "restore"):
        img = stock()[LO:HI] if c == "restore" else open(a[1], "rb").read()
        write(enter(), img, keep=c == "write" and "--fresh" not in a)
    elif c == "check":
        p = enter(); p.ident(); s = stock(); d = p.read(0, SIZE)
        bad = [x for x in range(0, SIZE, SEC) if not LO <= x < HI and d[x:x + SEC] != s[x:x + SEC]]
        print("outside slot B: " + ("equal to stock" if not bad else "CHANGED " + str([hex(x) for x in bad])))
        print("slot B: " + ("stock" if d[LO:HI] == s[LO:HI] else "custom"))
        sys.exit(bool(bad))
    elif c == "run":
        p = enter(); p.ident(); print(p.cmd("runapp"))
    elif c == "log":
        sym = {n: int(v, 16) for v, n in (l.split() for l in open(os.path.join(HERE, "build/ram.txt")))}
        p = enter(int(a[1]) if len(a) > 1 else 150)
        nv = struct.unpack("<IIII16B8B", ram(p, sym["dg_nv"], 40))
        print("boot record: magic %08x%s, run %u, boots %u, rst %02x" %
              (nv[0], "" if nv[0] == 0x6447A5C3 else " (NOT VALID)", nv[1], nv[2], nv[3]))
        print("last checkpoint per boot (index boots%16):", " ".join("%02x" % x for x in nv[4:20]))
        head = struct.unpack("<I", ram(p, sym["gp_log_head"], 4))[0]
        ring = ram(p, sym["gp_log_ring"], 4096)
        n = min(head, 4096)
        print(f"log: {head} B written")
        print(bytes(ring[(head - n + i) & 4095] for i in range(n)).decode("latin1").replace("\r", "") if head < 1 << 24 else "(bad counter)")
    elif c == "ram":
        d = ram(enter(), int(a[1], 0), int(a[2], 0))
        open(a[3], "wb").write(d); print(f"{len(d)} B")
    else:
        sys.exit(__doc__)


main(sys.argv[1:])
