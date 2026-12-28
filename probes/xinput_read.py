# /// script
# requires-python = ">=3.10"
# dependencies = ["pyusb"]
# ///
"""Check the receiver's XInput side from the Mac (macOS binds no driver to it, so libusb can).

  uv run probes/xinput_read.py                 # descriptors Windows binds by + one state read
  uv run probes/xinput_read.py watch [SECS]    # print state changes (buttons by name, axes)
  uv run probes/xinput_read.py rumble BIG SMALL [SECS]   # 0..255 each, then stop

Needs Homebrew libusb. The receiver must be the XInput build (3537:01AE, notes/19).
"""
import struct, sys, time
import usb.core, usb.util

VID, PID = 0x3537, 0x01AE
BTN = {0: 'UP', 1: 'DOWN', 2: 'LEFT', 3: 'RIGHT', 4: 'START', 5: 'BACK', 6: 'LS', 7: 'RS',
       8: 'LB', 9: 'RB', 10: 'GUIDE', 12: 'A', 13: 'B', 14: 'X', 15: 'Y'}


def decode(p):
    if len(p) < 14 or p[0] != 0 or p[1] != 0x14:
        return None
    b, lt, rt, lx, ly, rx, ry = struct.unpack_from('<HBBhhhh', p, 2)
    names = [n for bit, n in BTN.items() if b >> bit & 1]
    return names, (lt, rt, lx, ly, rx, ry)


def main():
    dev = usb.core.find(idVendor=VID, idProduct=PID)
    if dev is None:
        sys.exit(f'no {VID:04x}:{PID:04x} on USB')
    mode = sys.argv[1] if len(sys.argv) > 1 else 'check'
    if mode == 'check':
        s = bytes(dev.ctrl_transfer(0x80, 6, 0x03EE, 0, 18))
        print('string 0xEE:', s.hex(' '), '->', s[2:16].decode('utf-16-le', 'replace'),
              f'vendor code 0x{s[16]:02x}' if len(s) > 16 else '')
        c = bytes(dev.ctrl_transfer(0xC0, s[16] if len(s) > 16 else 0x90, 0, 4, 40))
        print('compat id   :', c.hex(' '))
        print('  interface', c[16], 'compatibleID', c[18:26].rstrip(b'\0').decode())
    usb.util.claim_interface(dev, 0)
    try:
        if mode == 'rumble':
            big, small = int(sys.argv[2]), int(sys.argv[3])
            secs = float(sys.argv[4]) if len(sys.argv) > 4 else 1.0
            dev.write(0x02, bytes([0, 8, 0, big, small, 0, 0, 0]))
            time.sleep(secs)
            dev.write(0x02, bytes([0, 8, 0, 0, 0, 0, 0, 0]))
            print(f'rumble {big}/{small} for {secs}s, then 0/0')
            return
        end = time.time() + (float(sys.argv[2]) if mode == 'watch' and len(sys.argv) > 2 else 60)
        last = None
        while time.time() < end:
            try:
                p = bytes(dev.read(0x82, 32, timeout=500))
            except usb.core.USBTimeoutError:
                continue
            d = decode(p)
            if d is None:
                print('other:', p.hex(' '))
            elif d != last:
                names, (lt, rt, lx, ly, rx, ry) = d
                print(f'{time.strftime("%H:%M:%S")} btn {"+".join(names) or "-":24} '
                      f'LT {lt:3} RT {rt:3}  L {lx:6} {ly:6}  R {rx:6} {ry:6}', flush=True)
                last = d
            if mode == 'check':
                break
    finally:
        usb.util.release_interface(dev, 0)


if __name__ == '__main__':
    main()
