#!/usr/bin/env python3
"""What Moonlight's own SDL3 sees of a gamepad (macOS), via ctypes.

  python3 probes/sdl_pad_probe.py                 list joysticks: name, VID:PID, GUID,
                                                  gamepad or not, SDL's mapping, counts
  python3 probes/sdl_pad_probe.py watch [SECS]    also print every button / axis / hat
                                                  change of the first 3537:* joystick
  python3 probes/sdl_pad_probe.py try 'MAPPING'   add a mapping string, then watch the
                                                  result as a gamepad (SDL names)

SDL is /Applications/Moonlight.app/Contents/Frameworks/libSDL3.dylib unless
SDL3_LIB is set. stdlib only.
"""
import ctypes as C
import os
import sys
import time

LIB = os.environ.get("SDL3_LIB", "/Applications/Moonlight.app/Contents/Frameworks/libSDL3.dylib")
sdl = C.CDLL(LIB)


class GUID(C.Structure):
    _fields_ = [("data", C.c_uint8 * 16)]


def fn(name, res, *args):
    f = getattr(sdl, name)
    f.restype = res
    f.argtypes = list(args)
    return f


Init = fn("SDL_Init", C.c_bool, C.c_uint32)
GetError = fn("SDL_GetError", C.c_char_p)
GetJoysticks = fn("SDL_GetJoysticks", C.POINTER(C.c_uint32), C.POINTER(C.c_int))
NameFor = fn("SDL_GetJoystickNameForID", C.c_char_p, C.c_uint32)
GuidFor = fn("SDL_GetJoystickGUIDForID", GUID, C.c_uint32)
GuidStr = fn("SDL_GUIDToString", None, GUID, C.c_char_p, C.c_int)
VidFor = fn("SDL_GetJoystickVendorForID", C.c_uint16, C.c_uint32)
PidFor = fn("SDL_GetJoystickProductForID", C.c_uint16, C.c_uint32)
VerFor = fn("SDL_GetJoystickProductVersionForID", C.c_uint16, C.c_uint32)
IsGamepad = fn("SDL_IsGamepad", C.c_bool, C.c_uint32)
MappingFor = fn("SDL_GetGamepadMappingForID", C.c_void_p, C.c_uint32)
Open = fn("SDL_OpenJoystick", C.c_void_p, C.c_uint32)
NAxes = fn("SDL_GetNumJoystickAxes", C.c_int, C.c_void_p)
NButtons = fn("SDL_GetNumJoystickButtons", C.c_int, C.c_void_p)
NHats = fn("SDL_GetNumJoystickHats", C.c_int, C.c_void_p)
Update = fn("SDL_UpdateJoysticks", None)
Axis = fn("SDL_GetJoystickAxis", C.c_int16, C.c_void_p, C.c_int)
Button = fn("SDL_GetJoystickButton", C.c_bool, C.c_void_p, C.c_int)
Hat = fn("SDL_GetJoystickHat", C.c_uint8, C.c_void_p, C.c_int)
AddMapping = fn("SDL_AddGamepadMapping", C.c_int, C.c_char_p)
OpenPad = fn("SDL_OpenGamepad", C.c_void_p, C.c_uint32)
PadButton = fn("SDL_GetGamepadButton", C.c_bool, C.c_void_p, C.c_int)
PadAxis = fn("SDL_GetGamepadAxis", C.c_int16, C.c_void_p, C.c_int)
Free = fn("SDL_free", None, C.c_void_p)

INIT_JOYSTICK, INIT_GAMEPAD = 0x200, 0x2000
PAD_BUTTONS = ["a", "b", "x", "y", "back", "guide", "start", "leftstick", "rightstick", "leftshoulder",
               "rightshoulder", "dpup", "dpdown", "dpleft", "dpright", "misc1", "paddle1", "paddle2",
               "paddle3", "paddle4", "touchpad", "misc2", "misc3", "misc4", "misc5", "misc6"]
PAD_AXES = ["leftx", "lefty", "rightx", "righty", "lefttrigger", "righttrigger"]


def joysticks():
    n = C.c_int(0)
    p = GetJoysticks(C.byref(n))
    ids = [p[i] for i in range(n.value)] if p else []
    if p:
        Free(p)
    return ids


def guid(j):
    b = C.create_string_buffer(64)
    GuidStr(GuidFor(j), b, 64)
    return b.value.decode()


def main(a):
    if not Init(INIT_JOYSTICK | INIT_GAMEPAD):
        sys.exit("SDL_Init: " + GetError().decode())
    end = time.time() + 2.0                 # let IOKit / GameController report the devices
    while time.time() < end:
        Update()
        time.sleep(0.02)
    ids = joysticks()
    if not ids:
        print("no joysticks")
    target = None
    for j in ids:
        m = MappingFor(j)
        ms = C.cast(m, C.c_char_p).value.decode() if m else None
        if m:
            Free(m)
        js = Open(j)
        counts = f"axes {NAxes(js)} buttons {NButtons(js)} hats {NHats(js)}" if js else "open failed: " + GetError().decode()
        print(f"[{j}] {NameFor(j).decode(errors='replace')!r} {VidFor(j):04x}:{PidFor(j):04x} v{VerFor(j):04x} "
              f"guid {guid(j)} gamepad={IsGamepad(j)} {counts}")
        print(f"     mapping: {ms}")
        if VidFor(j) == 0x3537 and js and target is None:
            target = (j, js)
    if not a or target is None:
        return
    j, js = target
    if a[0] == "try":
        print("add mapping:", AddMapping(a[1].encode()), "gamepad now:", IsGamepad(j))
        gp = OpenPad(j)
        if not gp:
            sys.exit("open gamepad: " + GetError().decode())
        secs = float(a[2]) if len(a) > 2 else 60
        last = None
        end = time.time() + secs
        while time.time() < end:
            Update()
            st = ([PAD_BUTTONS[i] for i in range(len(PAD_BUTTONS)) if PadButton(gp, i)],
                  {PAD_AXES[i]: PadAxis(gp, i) // 4096 for i in range(6) if abs(PadAxis(gp, i)) > 8000})
            if st != last:
                print(f"{time.time() % 1000:8.2f} buttons {st[0]} axes {st[1]}", flush=True)
                last = st
            time.sleep(0.01)
        return
    secs = float(a[1]) if len(a) > 1 else 60
    nb, na, nh = NButtons(js), NAxes(js), NHats(js)
    prev_b = [Button(js, i) for i in range(nb)]
    rest = [Axis(js, i) for i in range(na)]
    prev_a = list(rest)
    prev_h = [Hat(js, i) for i in range(nh)]
    print(f"watching {secs:.0f} s (axes at rest: {rest})", flush=True)
    end = time.time() + secs
    while time.time() < end:
        Update()
        t = f"{time.time() % 1000:8.2f}"
        for i in range(nb):
            v = Button(js, i)
            if v != prev_b[i]:
                print(f"{t} button b{i} {'down' if v else 'up'}", flush=True)
                prev_b[i] = v
        for i in range(na):
            v = Axis(js, i)
            if abs(v - prev_a[i]) > 12000:
                print(f"{t} axis a{i} {v}", flush=True)
                prev_a[i] = v
        for i in range(nh):
            v = Hat(js, i)
            if v != prev_h[i]:
                print(f"{t} hat h{i} {v}", flush=True)
                prev_h[i] = v
        time.sleep(0.005)


if __name__ == "__main__":
    main(sys.argv[1:])
