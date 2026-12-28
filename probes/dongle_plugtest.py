# /// script
# dependencies = ["pyserial"]
# ///
"""Spoken cold-plug test of BR23 USB_KEY entry on the dongle, Pico locked to 30 us.
Sends the Pico only `status`, `rekey` and the console timing key `2`; nothing to the flash.
Usage: uv run probes/dongle_plugtest.py <cdc0> <cdc1> <log> [wins] [minutes]"""
import subprocess, sys, time, serial

c0, c1, logp = sys.argv[1:4]
wins = int(sys.argv[4]) if len(sys.argv) > 4 else 8
end = time.time() + 60 * float(sys.argv[5] if len(sys.argv) > 5 else 110)
log = open(logp, "ab", buffering=0)


def note(m, speak=None):
    line = f"\n### {time.strftime('%T')} {m}\n"
    log.write(line.encode())
    print(line.strip(), flush=True)
    if speak:
        subprocess.run(["say", speak])


class Port:
    def __init__(self, path):
        self.path, self.s = path, None

    def io(self, tx=None):
        """Write tx, return what is readable; None when the port is away."""
        try:
            if not self.s:
                self.s = serial.Serial(self.path, 115200, timeout=0.3, write_timeout=2)
            if tx:
                self.s.write(tx)
            return self.s.read(4096)
        except (OSError, serial.SerialException):
            if self.s:
                self.s.close()
            self.s = None
            time.sleep(0.2)
            return None


con, dat = Port(c0), Port(c1)


def pump():
    d = con.io() or b""
    log.write(d)
    return d


def uboot():
    r = dat.io(b"status\n")
    return None if not r or b"uboot=" not in r else b"uboot=1" in r


def arm():
    """Forced keying, locked to 30 us. True once the console confirms the lock."""
    dat.io(b"rekey\n")
    t, seen = time.time(), b""
    sent = 0
    while time.time() - t < 25:
        seen += pump()
        if b"KEY: sending" in seen or b"KEY:" in seen and b"packets, mode" in seen:
            if b"30 us (locked)" in seen:
                return True
            if time.time() - sent > 3:
                con.io(b"2\n")
                sent = time.time()
    return False


def wait_state(want):
    while time.time() < end:
        pump()
        if uboot() is want:
            return True
    return False


got = 0
if uboot():
    note("start: dongle in UBOOT", "Ready. Please unplug the dongle.")
    wait_state(False)
while got < wins and time.time() < end:
    time.sleep(1)
    locked = arm()
    note(f"armed locked={locked}", "Plug it in.")
    t = nag = time.time()
    tail = b""
    while time.time() < end and uboot() is not True:
        # A miss can reboot the Pico, which drops the speed lock: set it again.
        tail = (tail + pump())[-400:]
        keys = [x for x in tail.split(b"\n")[:-1] if b"packets, mode" in x]
        if keys and b"(locked)" not in keys[-1]:
            con.io(b"2\n")
            note("speed lock lost, set again")
            tail = b""
        if time.time() - nag > 25:
            note("no entry in 25 s", "Not yet. Unplug, wait ten seconds, and plug in again.")
            nag = time.time()
    if time.time() >= end:
        break
    got += 1
    note(f"HIT {got}/{wins} after {time.time() - t:.0f}s",
         "Got it. All finished, leave it plugged in." if got == wins else f"Got it, {got}. Unplug it.")
    if got < wins:
        wait_state(False)
        note("unplugged")
note(f"done hits={got}")
