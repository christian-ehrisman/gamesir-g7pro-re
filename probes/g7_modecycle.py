"""Unattended mode-switch cycle test for the G7 Pro (notes/24).

Drives the controller's simulated switch over CDC (`pwr sw ...`, `pwr home`)
and watches both the controller and the receiver (dongle) logs:

  dongle side, connected
    -> `pwr sw mid`     restart into WIRED (dongle must see a disconnect)
                        --wired: the cable gamepad too (re-enumeration as
                        HID + CDC, macOS lists 3537:01AD, `hidtest 1`
                        collected by the host, console back)
    -> `pwr sw dongle`  restart into CHARGE (radio off, ring dark)
    -> `pwr home`       BT starts; time until the dongle reports HID up

Usage: uv run probes/g7_modecycle.py [--cycles 10] [--wired] [--log file]
Stdlib only.  Ends with `pwr sw auto` (real switch again).
"""
import argparse
import errno
import glob
import os
import re
import select
import subprocess
import sys
import termios
import time

DGL = "/dev/cu.usbmodem14102"


def ctl_path():
    """The controller's CDC port: its name can change when it re-enumerates
    with the gamepad (CDC moves from interface 0 to 1)."""
    c = sorted(glob.glob("/dev/cu.usbmodemG7PRO*"))
    return c[0] if c else None


def hid_listed(pid):
    try:
        out = subprocess.run(["hidutil", "list"], capture_output=True, text=True, timeout=10).stdout
    except Exception:
        return False
    return any(l.split()[:2] == ["0x3537", hex(pid)] for l in out.splitlines())


class Port:
    def __init__(self, path, log, tag):
        self.path, self.log, self.tag = path, log, tag   # path: str or callable
        self.fd, self.buf, self.lines = None, b"", []
        self.next_tickle = 0.0
        self.gone_at = None
        self.up_at = None

    def _resolve(self):
        return self.path() if callable(self.path) else self.path

    def _open(self):
        path = self._resolve()
        if not path:
            return
        try:
            fd = os.open(path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        except OSError:
            return
        try:
            a = termios.tcgetattr(fd)
            a[0] = a[1] = a[3] = 0
            a[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
            a[6][termios.VMIN] = 0
            a[6][termios.VTIME] = 0
            termios.tcsetattr(fd, termios.TCSANOW, a)
        except Exception:
            pass
        self.fd, self.buf = fd, b""
        self.up_at = time.monotonic()
        self.log.write(f"{time.strftime('%T')} {self.tag} === port up {path}\n")

    def _close(self):
        if self.fd is not None:
            try:
                os.close(self.fd)
            except OSError:
                pass
        self.fd = None
        self.gone_at = time.monotonic()
        self.log.write(f"{time.strftime('%T')} {self.tag} === port gone\n")

    def pump(self):
        if self.fd is None:
            path = self._resolve()
            if path and os.path.exists(path):
                self._open()
            return
        now = time.monotonic()
        if now >= self.next_tickle:
            self.next_tickle = now + 0.5
            try:
                os.write(self.fd, b"\r\n")
            except OSError:
                self._close()
                return
        r, _, _ = select.select([self.fd], [], [], 0)
        if not r:
            return
        try:
            data = os.read(self.fd, 4096)
        except BlockingIOError:
            return
        except OSError as e:
            if e.errno in (errno.ENXIO, errno.EIO, errno.EBADF, 6):
                self._close()
                return
            raise
        if not data:
            return
        self.buf += data
        while b"\n" in self.buf:
            line, self.buf = self.buf.split(b"\n", 1)
            s = line.decode("utf-8", "replace").rstrip("\r")
            if s.strip():
                self.lines.append((time.monotonic(), s))
                self.log.write(f"{time.strftime('%T')} {self.tag} {s}\n")

    def send(self, cmd):
        if self.fd is None:
            return False
        try:
            os.write(self.fd, cmd.encode() + b"\r\n")
        except OSError:
            self._close()
            return False
        self.log.write(f"{time.strftime('%T')} {self.tag} -> {cmd}\n")
        return True


def wait(ports, pred, timeout):
    """Pump until pred() returns a value (not None) or timeout -> None."""
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        for p in ports:
            p.pump()
        v = pred()
        if v is not None:
            return v
        time.sleep(0.02)
    return None


def find(port, text, since):
    for t, s in port.lines:
        if t >= since and text in s:
            return t, s
    return None


def send_when_up(ports, port, cmd, timeout=20.0):
    ok = wait(ports, lambda: True if port.fd is not None else None, timeout)
    if not ok:
        return False
    time.sleep(0.3)
    return port.send(cmd)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cycles", type=int, default=10)
    ap.add_argument("--pre-home", action="append", default=[],
                    help="CDC command sent in CHARGE mode right before `pwr home` (repeatable; "
                         "RAM settings like `btrs 0` do not survive the restarts)")
    ap.add_argument("--wired", action="store_true",
                    help="also check the cable gamepad in WIRED mode (firmware with g7_usb_hid)")
    ap.add_argument("--log", default=os.path.join(os.environ.get("TMPDIR", "/tmp"),
                                                  "opencode", "modecycle.log"))
    args = ap.parse_args()
    log = open(args.log, "w", buffering=1)
    c, d = Port(ctl_path, log, "C"), Port(DGL, log, "D")
    ports = [c, d]
    results = []
    wait(ports, lambda: True if c.fd is not None and d.fd is not None else None, 10)
    # Start state: dongle side, connected.
    t = time.monotonic()
    send_when_up(ports, c, "pwr sw dongle")
    send_when_up(ports, c, "bt")
    wait(ports, lambda: None, 2.0)
    for n in range(1, args.cycles + 1):
        r = {"n": n}
        # 1. into the middle
        t = time.monotonic()
        send_when_up(ports, c, "pwr sw mid")
        m = wait(ports, lambda: find(c, "mode: wired", t), 25)
        r["wired"] = round(m[0] - t, 1) if m else None
        disc = find(d, "hci event 05 value", t)
        r["disc"] = disc[1].split("value")[-1].strip() if disc else None
        if args.wired and m:
            tw = m[0]
            h = wait(ports, lambda: find(c, "opened the HID interface", tw), 20)
            r["hid"] = round(h[0] - tw, 1) if h else None
            r["enum"] = hid_listed(0x1AD)
            t2 = time.monotonic()
            send_when_up(ports, c, "hidtest 1")
            wait(ports, lambda: None, 0.6)
            send_when_up(ports, c, "usbhid")
            u = wait(ports, lambda: find(c, "usbhid: on", t2), 5)
            if u:
                g = dict(re.findall(r"(sent|flushed|ready) (\d+)", u[1]))
                r["sent"], r["flushed"], r["ready"] = (int(g.get(k, -1)) for k in ("sent", "flushed", "ready"))
            else:
                r["sent"] = r["flushed"] = r["ready"] = None
        # 2. out of the middle (cable in): charging only
        t = time.monotonic()
        send_when_up(ports, c, "pwr sw dongle")
        m = wait(ports, lambda: find(c, "mode: charging only", t), 25)
        r["charge"] = round(m[0] - t, 1) if m else None
        wait(ports, lambda: None, 1.0)
        for cmd in args.pre_home:
            send_when_up(ports, c, cmd)
            wait(ports, lambda: None, 0.3)
        # 3. Home: BT starts, connect
        t = time.monotonic()
        send_when_up(ports, c, "pwr home")
        m = wait(ports, lambda: find(d, "status event 8 value", t), 25)
        r["connect"] = round(m[0] - t, 2) if m else None
        drops = sum(1 for tt, s in c.lines if tt >= t and "link down" in s)
        r["drops"] = drops
        wait(ports, lambda: None, 1.5)      # role switch machine runs ~0.25 s after connecting
        r["rs"] = sum(1 for tt, s in c.lines if tt >= t and "bt: ev L 04" in s)
        results.append(r)
        print(r, flush=True)
        wait(ports, lambda: None, 3.0)
    send_when_up(ports, c, "pwr sw auto")
    wait(ports, lambda: None, 1.0)
    def wired_ok(r):
        return not args.wired or (r.get("hid") is not None and r.get("enum") and (r.get("sent") or 0) > 0
                                  and r.get("flushed") == 0)
    ok = [r for r in results if r["wired"] and r["charge"] and r["connect"] and wired_ok(r)]
    con = sorted(r["connect"] for r in ok)
    print(f"cycles {len(results)}, complete {len(ok)}"
          + (f", connect s min {con[0]} median {con[len(con)//2]} max {con[-1]}" if con else "")
          + f", drops {sum(r['drops'] for r in results)}"
          + f", role-switch events {sum(r.get('rs', 0) for r in results)}; log {args.log}")
    return 0 if len(ok) == len(results) else 1


if __name__ == "__main__":
    sys.exit(main())
