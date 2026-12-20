# usbkey-pico — BR23 USB_KEY recovery injector (RP2040 / Raspberry Pi Pico)

This is the hardware recovery path for the G7 Pro when the app image is
unreachable over USB (currently Code 43 `VID_0000&PID_0002` on `cpc`). It sends
the JieLi BR23 boot-ROM **USB_KEY** (`0x16EF`) on D+/D- and gets off the bus
the moment the chip acknowledges it, so the PC that stays wired to the
controller can provide the 1 ms USB SOFs needed for the ROM's oscillator
calibration. The controller then enumerates as `4c4a:2342` **BR23UBOOT1.00**
and can be flashed with `jl-uboot-tool`.

## Can I flash a board and plug it directly into the controller?

Short answer: **not with a simple USB_KEY sender, and not as a quick recovery
route.** The BR23 boot ROM needs a real USB host after the ACK (full-speed
SOFs every 1 ms) and then needs something that speaks the UBOOT
mass-storage/JL protocol to write the flash. A board plugged straight into the
controller would have to be:

1. a bit-banged USB_KEY injector on the same D+/D- pins,
2. a full-speed USB host that generates SOFs and enumerates `4c4a:2342`, and
3. a USB Mass Storage / JL UBOOT client with the image stored on-board.

That is a standalone firmware project (ESP32-S3 USB-OTG or RP2040 + PIO-USB
host), plus VBUS/CC and bus-switch wiring. The official JieLi updater dongle
is exactly MCU + signal injector + USB switch, but it still passes the bus to
a host (a PC) to do the actual flashing.

The much faster, lower-risk route is this firmware: the Pico is an inline
USB_KEY injector on a tapped cable and the **PC stays the USB host**. No
controller opening is needed, and no soldering is required if you use
screw-terminal USB breakouts and a breadboard (an optional cut spare cable
also works).

## What you need

- Raspberry Pi Pico / RP2040 board (3.3 V GPIO). Pico 2/RP2350 should also work
  with the `rpipico2` FQBN.
- Two (2) 1 kOhm resistors and two (2) 220 Ohm resistors.
- Breadboard + jumper wires.
- A no-solder USB tap: e.g. a USB-A female screw-terminal breakout and a USB-A
  male screw-terminal breakout, with a spare USB-A-to-USB-C cable to the
  controller. If your controller cable is USB-C to USB-C, use a USB-C breakout
  or a USB-A-to-USB-C adapter/cable; tap at the USB-A side so D+/D-/VBUS/GND
  are easy to identify.
- The Pico's own USB port goes to the PC for 5 V power and serial status (the
  Pico does not use its USB port for the controller bus).
- Optional: a USB charger for the Pico if you do not want serial; the LED
  still shows ACK.

Do **not** connect the Pico 3V3 pin directly to USB D+/D- or to USB VBUS. USB
VBUS (red) is passed straight through from PC to controller; only GND is
common with the Pico.

## Wiring

Use the Pico's GPIO numbers below (not physical header pin numbers). The
1 kOhm pull-ups must be switched by a GPIO so they disappear before the host
takes over; do not tie them permanently to 3V3.

```
  PC USB host
  (USB-A male breakout)
     VBUS  -------------------------------->  controller USB-C VBUS
     GND   ----+--------------------------->  controller USB-C GND
     D-    ----|-----------+---------------->  controller USB-C D-     (white on USB-A)
     D+    ----|---------+ |---------------->  controller USB-C D+     (green on USB-A)
               |         | |
               |         | +-- 220R --- Pico GP2  (D- drive/sense, open-drain)
               |         +---- 220R --- Pico GP3  (D+ drive/sense, open-drain)
               |
               +-- D- node -- 1k --- Pico GP4  (pull-up switch, high = on)
               +-- D+ node -- 1k --- Pico GP5  (pull-up switch, high = on)
               +----------------------------------> common with Pico GND

  Pico USB port  ---> PC USB (for 5 V power + 115200 baud serial console)
```

- `GP2` and `GP3` are open-drain: driven low or left high-Z; they never drive
  3.3 V onto the bus.
- `GP4` and `GP5` output 3.3 V through the 1 kOhm resistors only while keying;
  both are switched to high-Z immediately after the ACK.
- The Pico GND must be common with the tapped USB GND. The PC and Pico can be
  on the same PC/hub or separate power; common ground is the only shared rail.
- The 220 Ohm resistors sit between the Pico pin/node and the actual USB data
  wire (not between the pull-up and the node). This matches the proven
  `usbkey-mega2560` topology.

Pinout reference for Raspberry Pi Pico (physical header pins):

| Signal | Pico GPIO | Physical pin |
|---|---|---:|
| D- drive/sense | GP2 | 4 |
| D+ drive/sense | GP3 | 5 |
| D- pull-up switch | GP4 | 6 |
| D+ pull-up switch | GP5 | 7 |
| GND | GND | 3 or 38 |

### Reusing a Pico with a pre-wired GP0/GP1 USB-A header

If your Pico already has a USB-A header wired from a previous Pico-PIO-USB
project as `GP0 (TX0) -> D+`, `GP1 (RX0) -> D-`, `pin 40 (VBUS) -> VBUS`,
`pin 38 (GND) -> GND`, that header is a **USB host port**: it has no PC
pass-through. The injector still needs the PC (CPC/Mac) on the same
D+/D-/GND bus (via a tapped cable/breakout) to act as host and send SOFs after
the ACK. Plugging the header straight into the controller leaves the Pico alone
on the bus, which is the deferred standalone-host route, not this firmware.

Flash the GP0/GP1 build:
`tools/usbkey-pico/build/gp0-gp1/usbkey-pico.ino.uf2` (sha256
`92b2541108bca4807028c5a906a2e5d8236e7cd0475949bd17e04a1ce3085c3c`), which
maps `DP=GP0`, `DM=GP1`, `PU_DP=GP2`, `PU_DM=GP3`.

Keep the existing `GP0->D+`, `GP1->D-`, `pin 38 GND->GND` wiring and add two
1 kOhm switchable pull-ups:

- `GP2 -> 1 kOhm -> GP0/D+ node`
- `GP3 -> 1 kOhm -> GP1/D- node`

In this build GP0/GP1 are open-drain (low or high-Z), so they can sit directly
on the USB data lines; no series resistors are required (22-220 Ohm in series
with the header data pins is harmless). **Do not connect pin 40 (VBUS) to the
tapped PC VBUS**: power the Pico from its own micro-USB port (connected to the
PC for power + serial) or a separate 5 V source, and leave the header's VBUS
wire disconnected/cut. The PC's VBUS passes straight through the tap to the
controller only.

| Signal | GP0/GP1 build | Pico physical pin |
|---|---|---:|
| D+ drive/sense | GP0 | 1 |
| D- drive/sense | GP1 | 2 |
| D+ pull-up switch | GP2 | 4 |
| D- pull-up switch | GP3 | 5 |
| GND | GND | 38 |
| VBUS | leave disconnected in inline tap setup | 40 |

Rebuild with:

```sh
USBKEY_DEFINES='-DG7_USBKEY_PIN_DP=0 -DG7_USBKEY_PIN_DM=1 -DG7_USBKEY_PIN_PU_DP=2 -DG7_USBKEY_PIN_PU_DM=3' \
  tools/usbkey-pico/build.sh rp2040:rp2040:rpipico build/gp0-gp1
```

## Build / flash the Pico

Prebuilt standard GP2/GP3/GP4/GP5 image: `tools/usbkey-pico/build/usbkey-pico.ino.uf2`
(sha256 `087c35675e1d7e9f4167a21ba47f1c1ab88919f4f3d736a6a96e3595888f552e`).
Prebuilt GP0/GP1 header image: `tools/usbkey-pico/build/gp0-gp1/usbkey-pico.ino.uf2`
(sha256 `92b2541108bca4807028c5a906a2e5d8236e7cd0475949bd17e04a1ce3085c3c`).

To rebuild with a local `arduino-cli` + Arduino-Pico core:

```sh
tools/usbkey-pico/build.sh                 # default rp2040:rp2040:rpipico
tools/usbkey-pico/build.sh rp2040:rp2040:rpipico2
```

Flashing:

1. Unplug the Pico from everything.
2. Hold **BOOTSEL** and plug the Pico into the PC (or Mac) USB port; release
   BOOTSEL when the `RPI-RP2` drive appears.
3. Copy the matching `usbkey-pico.ino.uf2` to `RPI-RP2`.
4. The Pico reboots and prints on its USB CDC serial port at **115200 8N1**.
   On Windows it creates a COM port; open it with a serial terminal if you
   want status/commands. The built-in LED is off while keying and on after an
   ACK. You do not need serial open for the automatic mode rotation.

Serial commands:

| key | action |
|---|---|
| `r` | restart keying |
| `l` | listen mode (release the bus, print D+/D- changes) |
| `1`..`6` | lock one mode (`1` = clock D+, data D-, 3 us; `2` = same at 30 us) |
| `a` | rotate all modes again (default) |

Known BR23 ACKs are clock D+, data D-, at 3 or 30 us, so mode `1`/`2` are the
ones to try first if auto-rotation misses a short boot window.

## Recovery procedure on CPC (Windows)

1. **Verify the backup before doing anything that can write flash** (on Mac or
   copy the file path to CPC):
   `binaries/g7pro-official/backups/controller-v255-full-flash.bin`
   must be 1,048,576 bytes with sha256
   `e158b1b4f264257bd62555f9d53393661d88e289457e773868d870e3f640bc16`.
2. Wire the tap between CPC and controller as above. Keep the controller on
   the **`VID_2109&PID_2822` hub port 3** (the port that previously hosted
   `4c4a:2342`) or another USB 2.0 hub port with no other low/full-speed
   traffic. Unplug the `3537:109C` dongle during recovery so it does not share
   the bus with the controller's SOF check.
3. Plug the Pico into CPC (or power it) and confirm it is keying (LED off).
   Serial status should show `line check ... D+ high, D- high` and `keying...`.
4. Force a real controller power-cycle while the Pico is keying:
   tap the rear **reset pinhole** (forces power-off), then **short-press the
   logo/Home button** to power on (the logo LED may stay dark on the stale
   custom image; that is fine). You can also try unplug/replug USB-C at the
   controller while keying, but the pinhole + short logo press is the reliable
   cold cycle.
5. Watch the Pico LED. On an ACK it turns on and serial prints `ACK received`.
   If it never does, lock mode `1` (or `2`) over serial and tap pinhole/logo
   again. Once the key is accepted, the Pico removes its pull-ups and stays
   off the bus; the controller's ROM should enumerate on CPC as
   `USB\VID_4C4A&PID_2342` **BR23 UBOOT1.00** / `USBSTOR\DISK&VEN_BR23...`.
6. Flash the fresh `81cc1c6` slot image from CPC with the staged
   `jl-uboot-tool` (`C:\Users\chris\AppData\Local\Temp\jl-uboot-tool\`):

   ```powershell
   # Find the UBOOT volume path (example; it has been \\.\HardDiskVolume9):
   #   Get-PnpDevice -PresentOnly | ? InstanceId -like '*VID_4C4A&PID_2342*'
   python jluboottool.py --chip br23 --device '\\.\HardDiskVolume9' `
     "write 0x86000 C:\path\to\g7pro-slot.bin"
   python jluboottool.py --chip br23 --device '\\.\HardDiskVolume9' reset
   ```

   The image to write is
   `impl/g7pro-fw/build/g7pro-slot.bin` (427,959 bytes, sha256
   `01f18db57d201be640529c831aeeaa9de7130c77baa484d55a332011fd113eaf`),
   written at SPI `0x86000` (slot B only; do not write the full backup over
   the chip).

   If the controller instead enumerates on the Mac, use
   `scripts/g7.sh vm-write impl/g7pro-fw/build/g7pro-slot.bin 0x86000`.

7. After reset, verify the controller enumerates as the custom CDC
   `3537:01ab` and capture the boot log (`notes/08`, `notes/11`): expect
   `g7pro Stage-1 bring-up`, `bt: start rc=0`, `bt: init ok`, real MAC/name,
   and `g7_bt_step` reaching 12.

## Sources / background

- `third_party/c2-open-firmware/tools/usbkey-mega2560/` — original Arduino
  Mega sketch and wiring (5 V divider version, proven on a C2 with fast plug
  swap). This Pico version replaces the 5 V dividers with 3.3 V switchable
  pull-ups and adds a both-lines/defer-pull-up check so a Windows port reset
  is not mistaken for an ACK.
- `third_party/jl-uboot-tool/docs/how-to-enter-uboot.md` — USB_KEY waveform,
  ACK timing, SOF oscillator calibration, and USB hub isolation notes.
