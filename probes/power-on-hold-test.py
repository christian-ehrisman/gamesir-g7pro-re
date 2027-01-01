# /// script
# requires-python = ">=3.10"
# ///
"""Live test for HYPOTHESES #40 (and #39): power-on by holding Home 2 s, amber ring while held.

Controller on the Mac's USB cable, any switch position. Spoken steps (macOS `say`), each retried
when the person misses it:
  1. tap Home              -> must stay off;
  2. hold Home ~1 s        -> amber while held, must stay off;
  3. hold Home ~8 s        -> amber 2 s, then white; must turn on and stay on (no Home-held off);
  4. unplug, plug back in  -> a plug-in wake: must turn on.
Between steps the script switches the controller off itself (`pwr off`).  "Off" is judged by
the console not answering: on the cable the Mac can keep a stale port node after a soft-off.
"""
import glob
import os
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
                    data = os.read(self.fd, 4096)
                    if not data:
                        self.gone = True
                    self.buf += data
            except BlockingIOError:
                pass
            except OSError:
                self.gone = True

    def close(self):
        try:
            os.close(self.fd)
        except OSError:
            pass


def interesting(line):
    return any(k in line for k in ("power", "pwr:", "guard:", "mode:", "crash:", "boot:"))


def wait_for_port(timeout):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        if port_path():
            return True
        time.sleep(0.05)
    return False


def answers():
    """`pwr` gets a reply: the firmware is running.  Prints wk@boot."""
    path = port_path()
    if not path:
        return False
    try:
        p = Port(path)
    except OSError:
        return False
    try:
        p.cmd("pwr")
        for line in p.lines(2.0):
            if "wk@boot" in line:
                print("  ", line)
                return True
        return False
    finally:
        p.close()


def switch_off():
    """`pwr off`, then wait until the console stops answering. False if it keeps answering."""
    for _ in range(20):
        if answers():
            break
        time.sleep(0.5)
    else:
        return True                     # already off
    p = Port(port_path())
    p.cmd("pwr off")
    for line in p.lines(4):
        if interesting(line):
            print("  ", line)
    p.close()
    end = time.monotonic() + 15
    while time.monotonic() < end:
        if not answers():
            return True
        time.sleep(1)
    return False


def watch(window):
    """Read every console that shows up for `window` s.  Returns (on_at_end, lines)."""
    seen = []
    end = time.monotonic() + window
    while time.monotonic() < end:
        path = port_path()
        if not path:
            time.sleep(0.05)
            continue
        try:
            p = Port(path)
        except OSError:
            time.sleep(0.05)
            continue
        for line in p.lines(max(0.1, end - time.monotonic())):
            if interesting(line):
                print("  ", line)
                seen.append(line)
        p.close()
        time.sleep(0.05)
    return answers(), seen


def step_stays_off(prompt, name):
    for attempt in range(3):
        if not switch_off():
            say("The controller did not switch off. Stopping the test.")
            sys.exit(2)
        time.sleep(1.5)
        say(prompt)
        on, seen = watch(15)
        if not on:
            print(f"{name}: PASS (stayed off; {len(seen)} console lines)")
            return True
        if any("power: on (Home held" in l for l in seen):
            say("It turned on, so Home was held for 2 seconds or more. Let's do that step again.")
            continue
        say("Failed. It stayed on.")
        print(f"{name}: FAIL")
        return False
    say("Skipping this step.")
    print(f"{name}: SKIPPED")
    return None


def step_turns_on(prompt, name, want, retry_hint):
    for attempt in range(3):
        if not switch_off():
            say("The controller did not switch off. Stopping the test.")
            sys.exit(2)
        time.sleep(1.5)
        say(prompt)
        on, seen = watch(30)
        on_line = [l for l in seen if "power: on (" in l]
        off_line = [l for l in seen if "power: off" in l]
        if on and any(want in l for l in on_line) and not off_line:
            print(f"{name}: PASS ({on_line[0]})")
            return True
        if not on and not seen:
            say("I did not see it wake. Let's do that step again.")
            continue
        if any("let go before" in l for l in off_line):
            say(retry_hint)
            continue
        say("Failed.")
        print(f"{name}: FAIL (on={on}, on_lines={on_line}, off_lines={off_line})")
        return False
    say("Skipping this step.")
    print(f"{name}: SKIPPED")
    return None


def main():
    say("Power-on test. Keep the controller on the Mac's cable. I will switch it off before each step.")
    r1 = step_stays_off("Step 1. Tap the Home button once, quickly.", "tap")
    r2 = step_stays_off("Step 2. Hold the Home button for about one second, then let go. "
                        "The ring should glow amber while you hold it.", "hold 1 s")
    r3 = step_turns_on("Step 3. Hold the Home button for about 8 seconds, then let go. "
                       "The ring should be amber for 2 seconds, then turn white.",
                       "hold 8 s", "Home held",
                       "It switched off, so Home was let go before 2 seconds. Let's do that step again.")
    r4 = step_turns_on("Step 4. Unplug the cable from the controller, wait 3 seconds, "
                       "then plug it back in. Don't press any buttons.",
                       "plug-in", "plug-in",
                       "It switched off. Let's do that step again, without pressing Home.")
    results = {"tap": r1, "hold 1 s": r2, "hold 8 s": r3, "plug-in": r4}
    print("results:", results)
    if all(v is True for v in results.values()):
        say("All passed. The controller is on. Thank you.")
        sys.exit(0)
    say("Some steps did not pass. The details are in the terminal.")
    sys.exit(1)


if __name__ == "__main__":
    main()
