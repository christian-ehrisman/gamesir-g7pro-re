# /// script
# requires-python = ">=3.10"
# ///
"""Live test for HYPOTHESES #39: holding Home to wake the controller must not switch it off again.

Spoken steps (macOS `say`), patient waits:
  1. switch to the receiver position (waits until BT is up);
  2. `pwr off`; then the person holds Home ~8 s and lets go;
  3. after the wake, watch 25 s: PASS if the console stays and no Home-held power-off is logged.
"""
import glob
import os
import re
import select
import subprocess
import sys
import termios
import time


def say(text):
    print(f"\n>>> {text}\n", flush=True)
    subprocess.run(["say", text], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def port_path():
    c = sorted(glob.glob("/dev/cu.usbmodemG7PRO*"))
    return c[0] if c else None


class Port:
    def __init__(self, path):
        self.fd = os.open(path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        a = termios.tcgetattr(self.fd)
        a[0] = a[1] = a[3] = 0
        a[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
        a[6][termios.VMIN] = a[6][termios.VTIME] = 0
        termios.tcsetattr(self.fd, termios.TCSANOW, a)
        self.buf = b""
        self.gone = False

    def cmd(self, text):
        try:
            os.write(self.fd, text.encode() + b"\n")
        except OSError:
            self.gone = True

    def lines(self, timeout):
        end = time.monotonic() + timeout
        while not self.gone:
            while b"\n" in self.buf:
                line, self.buf = self.buf.split(b"\n", 1)
                yield line.decode("latin1").strip()
            left = end - time.monotonic()
            if left <= 0:
                return
            try:
                r, _, _ = select.select([self.fd], [], [], min(left, 0.2))
                if r:
                    self.buf += os.read(self.fd, 4096)
            except BlockingIOError:
                pass
            except OSError:
                self.gone = True

    def close(self):
        try:
            os.close(self.fd)
        except OSError:
            pass


def bt_state():
    """(ready, conn) from `bt`, or None if the console is not there."""
    path = port_path()
    if not path:
        return None
    p = Port(path)
    try:
        p.cmd("bt")
        for line in p.lines(1.5):
            m = re.search(r"bt: ready=(\d) conn=(\d)", line)
            if m:
                return int(m.group(1)), int(m.group(2))
        return None
    finally:
        p.close()


def main():
    say("Home wake test. Move the mode switch to the receiver position, the one you use with the dongle.")
    t0 = time.monotonic()
    while True:
        st = bt_state()
        if st and st[0] == 1:
            break
        if time.monotonic() - t0 > 600:
            say("I did not see Bluetooth start. Stopping the test.")
            sys.exit(2)
        time.sleep(2)
    print(f"Bluetooth up (connected={st[1]})")
    p = Port(port_path())
    p.cmd("pwr off")
    for line in p.lines(3):
        if "pwr" in line:
            print(line)
    p.close()
    say("The controller is switching off. When its lights are out, hold the Home button for 8 seconds, then let go.")
    t0 = time.monotonic()
    while port_path() and time.monotonic() - t0 < 15:
        time.sleep(0.2)
    if port_path():
        say("It did not switch off. Stopping the test.")
        sys.exit(2)
    print("off; waiting for the Home hold")
    t0 = time.monotonic()
    while not port_path():
        if time.monotonic() - t0 > 600:
            say("I did not see it wake up. Stopping the test.")
            sys.exit(2)
        time.sleep(0.1)
    print(f"woke after {time.monotonic() - t0:.0f} s; watching 25 s")
    time.sleep(0.3)
    p = Port(port_path())
    bad = []
    for line in p.lines(25):
        if any(k in line for k in ("pwr", "power", "mode:", "boot:", "crash")):
            print(line)
        if "powering off" in line or "Home held" in line:
            bad.append(line)
    gone = p.gone or not port_path()
    p.close()
    st = bt_state()
    print(f"after 25 s: console {'gone' if gone else 'present'}, bt (ready, conn) = {st}")
    if gone or bad:
        say("Failed. It switched off again.")
        sys.exit(1)
    say("Passed. The controller stayed on after the long Home press. Thank you.")


if __name__ == "__main__":
    main()
