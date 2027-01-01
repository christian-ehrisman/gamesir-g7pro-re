# /// script
# requires-python = ">=3.10"
# ///
"""Capture every console line of the boots after two wakes (HYPOTHESES #42, #43).

Controller on the Mac cable.  Spoken steps:
  A. the script switches it off; the person holds Home ~3 s;
  B. the script switches it off; the person unplugs the cable, waits 3 s, plugs it back in.
Each boot's lines go to the terminal and probes/out/wake-capture-<time>.log.
"""
import glob
import os
import select
import subprocess
import sys
import termios
import time

OUT = time.strftime("probes/out/wake-capture-%Y%m%d-%H%M%S.log")


def say(text):
    print(f"\n>>> {text}\n", flush=True)
    subprocess.run(["say", text], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def port_path():
    c = sorted(glob.glob("/dev/cu.usbmodemG7PRO*"))
    return c[0] if c else None


def open_port(path):
    fd = os.open(path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    a = termios.tcgetattr(fd)
    a[0] = a[1] = a[3] = 0
    a[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
    a[6][termios.VMIN] = a[6][termios.VTIME] = 0
    termios.tcsetattr(fd, termios.TCSANOW, a)
    return fd


def read_for(fd, secs):
    buf, end = b"", time.monotonic() + secs
    while time.monotonic() < end:
        try:
            r, _, _ = select.select([fd], [], [], 0.1)
            if r:
                d = os.read(fd, 65536)
                if not d:
                    return buf, True
                buf += d
        except OSError:
            return buf, True
    return buf, False


def answers():
    path = port_path()
    if not path:
        return False
    try:
        fd = open_port(path)
        os.write(fd, b"pwr\n")
    except OSError:
        return False
    buf, _ = read_for(fd, 1.5)
    os.close(fd)
    return b"wk@boot" in buf


def switch_off():
    for _ in range(40):
        if answers():
            break
        time.sleep(0.5)
    else:
        return True
    fd = open_port(port_path())
    os.write(fd, b"pwr off\n")
    read_for(fd, 3)
    os.close(fd)
    for _ in range(15):
        if not answers():
            return True
        time.sleep(1)
    return False


def capture(label, window):
    """Wait up to 180 s for a console that answers, then log every line for `window` s."""
    lines = []
    end = time.monotonic() + 180
    while time.monotonic() < end:
        path = port_path()
        if not path:
            time.sleep(0.05)
            continue
        try:
            fd = open_port(path)
        except OSError:
            time.sleep(0.05)
            continue
        buf, gone = read_for(fd, 0.6)
        if not buf:
            os.close(fd)                # stale node: keep waiting
            time.sleep(0.1)
            continue
        more, gone = read_for(fd, window)
        buf += more
        os.close(fd)
        lines = buf.decode("latin1").splitlines()
        break
    with open(OUT, "a") as f:
        f.write(f"=== {label}\n")
        for l in lines:
            f.write(l + "\n")
    for l in lines:
        if any(k in l for k in ("keys:", "power", "mode:", "boot:", "guard:")):
            print("  ", l, flush=True)
    return lines


def main():
    os.makedirs("probes/out", exist_ok=True)
    say("Wake capture. Keep the controller on the Mac's cable. I am switching it off.")
    if not switch_off():
        say("It did not switch off. Stopping.")
        sys.exit(2)
    time.sleep(1)
    say("Step 1. Hold the Home button for about 3 seconds, then let go.")
    a = capture("home hold 3 s", 8)
    say("Thanks. I am switching it off again.")
    if not switch_off():
        say("It did not switch off. Stopping.")
        sys.exit(2)
    time.sleep(1)
    say("Step 2. Unplug the cable from the controller, wait 3 seconds, then plug it back in. "
        "Don't press any buttons.")
    b = capture("plug-in", 5)
    print(f"\nsaved {OUT} ({len(a)} + {len(b)} lines)", flush=True)
    say("Done. Thank you.")


if __name__ == "__main__":
    main()
