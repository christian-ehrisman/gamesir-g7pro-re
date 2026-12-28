# 19 — Custom dongle firmware (started 2026-12-22)

User decision: our own firmware on the stock G7 Pro dongle. Stock compatibility and audio are out
of scope. Supersedes the "backlog" status of path 2 in notes/15.
**Status 2026-12-23: working receiver. Paired with the controller, input reaches the Mac over USB.
Not tested: reconnect after power-off/replug, a Windows PC, `boot`, crash guard. No rumble/config yet.**

## Approach

Adapt the Cyclone 2 receiver, `third_party/c2-open-firmware/firmware/boards/dongle` (Apache-2.0;
docs in its `docs/dongle.md`): same chip (AC695X/BR23), same 512 KB flash, same entry `0x1E000C0`.
It is a **Bluetooth Classic HID host** built on the public SDK, so no private 2.4 GHz protocol is
needed, and our controller already is a BT Classic HID device. Its authors measured a 10.2 ms median
round trip and ~262 reports/s on the C2; nothing is measured on our hardware.

## Live unit (read-only PnP query on `cpc`, 2026-12-22)

- `USB\VID_3537&PID_109C&REV_0157`, Xbox GIP mode, driver `dc1-controller`, no HID children.
  Identified as the dongle from REV_0157 (inference: controller stock is REV_0255).
- The same PC saw REV_0147 then REV_0157 on 2026-12-13, so it was probably updated over USB.

## Entering the stock bootloader (static analysis of v1.57 app.bin; NOT tested live)

- `nvram_set_boot_state` (`0x021127f0`) has exactly one direct caller, `0x1e0d2dc`: prints
  "user set enter updata", boot state 2, soft reset (`0x1e0000 |= 0x10`).
- Gate `0x1e0d272..0x1e0d2ce`, state base `0x62d0`, pad report bytes at +0xa15..0xa17:
  `[a15] & 0xF0 == 0x10` (X), hat neutral (`& 8`), `[a16] == 0x20` (Menu), `[a17] & 3 == 1` (Home),
  +0x305 and +0x308 zero, counter +0xaa >= 2001 (about 2 s if the tick is 1 ms).
  Button names cross-checked with the report builder at `0x1e0dcfc`.
- So: **a linked stock pad holding X + Menu + Home should reboot the DONGLE into the bootloader.**
- Consequence: needs a pad speaking the stock link, i.e. stock firmware on the controller
  temporarily (slot B restore), unless a dongle button at power-up also does it.
- HID OUT `55 66 77 88` (`0x1e062ea`) only switches the USB mode to 0x0F; not a bootloader entry.
- The C2 docs say the ROM USB_KEY did not work through that receiver's plug, only on board pads.
  (Superseded for this dongle: see "USB_KEY through the plug".)

- The user confirms the G7 Pro dongle has **no button** (2026-12-22), so the C2 port's strongest
  recovery (button at power-up) does not exist here.
- Done 2026-12-23, see below. Procedure: Pico USB_KEY through the dongle's own plug, read-only (`pico-flash.sh info`).
  **First `pico-flash.sh clear` with nothing on the Pico's USB-A port, and confirm `state=EMPTY`:** a
  PENDING store auto-flashes the CONTROLLER image into whatever BR23 answers (the only guard is
  chip key 4317 / flash ID cd7114, and the dongle's key may also be 4317). Never `stage`/`flash`.

## USB_KEY through the plug: WORKS (2026-12-23)

- The Pico (USB-A adapter, store cleared) put the live dongle into `BR23 UBOOT1.00` through its own
  plug, no button and no opened case. ACK in timing mode 10 us, D+ released after 3452.9 ms, then
  UBOOT enumerated. This contradicts the C2 docs' result for their receiver.
- Earlier in the same run a plug-in gave a false ACK (stock app booted, `3537:109C` bcd 0157); the Pico
  rebooted into forced keying by itself. So expect to need several plug-ins. Repeatability, 2026-12-23:
  - Warm (br23loader running, Pico goes silent, chip resets itself, `rekey` catches it): **8/8**, about
    11 s each, ACK after 27 packets at 30 us, read-back matched each time. Without the loader running
    first, the ROM UBOOT does not reset itself and the Pico waits forever for D+ low.
  - Cold plug-ins with speed rotation 3/30/10 us: hit-or-miss (one round had no ACK in over 10 minutes,
    plug count unknown; the next hit within a minute, at 30 us).
  - Cold plug-ins locked to 30 us (`probes/dongle_plugtest.py`): started once, no result.
- `info`: chip key `4317`, type 3, flash ID `856013` (512 KB; reads at 0x80000 wrap to 0). The tool exits
  with an identity error because it expects the controller's `cd7114`: correct, and it blocks a cross-flash.
- Writes: see "Our firmware on the dongle" (`impl/g7pro-dongle/dg.py`, not `pico-flash.sh`).

## Backup

`binaries/g7pro-official/backups/dongle-v157-full-flash-20261223.bin`, 524288 B, sha256
`09b62db17f1bdd3e9eb532f501417ab665e9564bef424393cb4b98e788ce6cb0`; two full dumps were identical
(`probes/dongle_dump.py`, sends only `info`/`read`). Contains this unit's VM/BTIF data: keep private.

## Flash layout (confirmed on the dump; absolute flash addresses)

- `0x00000-0x00FFF` blank. Image base is **0x1000** (EOFFSET 1): .ufw offsets need +0x1000.
- JLFS header 0x1000 ("1.57", `JS_3103_DG`), uboot.boot 0x10C0.
- Slot A area 0x2B20 (app at 0x2BE0, 0x3C318 B): v1.47 (USB bcdDevice 0x0147 in it). Its directory
  header at 0x2B00 is zeroed, so it is not a bootable fallback.
- Slot B area 0x40520 (app at 0x405E0, 0x3C57C B): decrypted with key 0x4317, **byte-identical to the
  official v1.57 app**.
- VM 0x7DF00 (4 KB) and BTIF 0x7EF00 (4 KB), from the live area head and seen as data there. Neither is
  4 KB aligned, so the sectors 0x7D000-0x7EFFF are off limits as a whole. 0x7F000-0x7FFFF blank.
- Area cipher: 32-byte blocks, key ^ (offset from area start >> 2), key 0x4317.
- The C2 `image.json` layout (app at 0x11000) is WRONG for this image.
- `impl/flash-vm/flash.sh write` guards the CONTROLLER layout: never use it on the dongle.

## Our firmware on the dongle (2026-12-23)

Source `impl/g7pro-dongle/`; `build.sh` (Docker), `pack.py`, `dg.py` (flash/log through the Pico).

- **Layout:** slot B only. App at 0x405E0 (must end below 0x79000), our VM 0x79000 (8 KB) and BTIF
  0x7B000 (4 KB) inside the slot. Stock VM/BTIF and the boot chain are never written.
- **Write guard is in the Pico firmware**, by flash ID: dongle `[0x40000, 0x7D000)`, controller its own
  range, unknown chips refused. `dg.py guard-test`: 11 writes outside or misaligned, all refused.
  `dg.py` clears the slot's directory sector first and writes it last, then reads back the whole slot.
- **`dg.py restore`** (stock slot B) and **`dg.py check`** (all the rest equals the backup) were run live.
- First boot worked. 60 s test build: USB configured by the Pico as host; the generated Bluetooth address
  survived a reflash, so our VM works.
- USB is `3537:01AC` "G7 Pro receiver": CDC log/commands plus one HID interface.

### Ways back to the bootloader (no button)

| way | state |
|---|---|
| Pico as host sees `3537:01AC` and sends output report `0F 17 55 88` | works, 3 of 3 |
| no host has set USB up 30 s after start: the chip restarts, a keying Pico catches it | works, 2 of 2 |
| CDC `boot`; crash guard (3 bad boots) | written, not tested |
| cold plug-in while the Pico keys | hit or miss |

- Limit: once a host has set USB up, the 30 s restart is off until the next power-up. A Pico that is
  keying at that point waits forever ("still waiting for D+ low"): power-cycle the dongle, or restart the
  Pico as host so it can send the request.
- `pico-flash.sh bootsel` fails if a logger holds the Pico's CDC0: stop the logger first.

### Pairing and forwarding (2026-12-23, dongle in the Mac)

- Controller mode switch on the dongle side (no dongle pairing yet: discoverable), then CDC `bt pair`:
  found in 1 s, paired and connected in 4 s, first try.
- 90 s of buttons, D-pad, sticks, triggers: every report received was sent to USB (0 replaced, 0 flushed).
  Up to 100 reports/s; forwarding inside the dongle 21-26 us average, 32 us worst.
- Arrival at the Mac while moving: median gap 10.0 ms, p90 13.1 ms, so not the ~30 ms clumps seen over
  direct Mac Bluetooth (HYPOTHESES.csv). End-to-end latency not measured.
- Right stick Y peaked at 235 of 255 in this sweep: calibration or an incomplete circle, not checked.
- macOS opens Keyboard Setup Assistant because the interface includes a keyboard: harmless.

### Reconnect after a replug: FIXED 2026-12-23 on the controller (notes/21): zero-key put ignored + re-paging; replug reconnects in ~8 s

(original report:)

- 4 s after the replug the controller connected, then HCI 6D and a disconnect with reason 05 (authentication).
- The dongle still has a non-zero key for the controller (start-up log `lk:`, VM dump), so it did not lose it.
- Probable cause (static analysis, not yet tested): on the controller the library calls
  `put_link_key(addr, zero key)` for a peer whose type it recognises and that has no database record;
  `__wrap_put_link_key` (`g7pro-fw/src/target/sdk_wraps.c`) stores the zeros over the real key. The library's own
  `get_link_key` ignores zero keys. Fix: ignore all-zero keys there. See HYPOTHESES.csv.
- `dg_lk.c` keeps a second copy of the key on the dongle and compares it at start-up: a diagnostic for now.

### Handoff state (2026-12-23, side chat -> main thread)

- Dongle: in the Mac, running the `DG_NO_SEARCH` build with `dg_lk.c`; it searches only on CDC `bt pair`.
  It has a bond and a library key for the controller, but no `lk` copy yet (made at the next pairing).
- `impl/g7pro-dongle/build/dongle-slot.bin` is that same build. Stock again: `dg.py restore` (through the Pico).
- Reflash: `orb start`, `DG_NO_SEARCH=1 ./build.sh`, `orb stop`; dongle into the Pico (it asks our firmware for
  the bootloader by itself, about 10-15 s); `./dg.py write build/dongle-slot.bin`; dongle back into the Mac.
  `write` keeps the pairing; `--fresh` erases it. `./dg.py log` reads the last run's log from the Pico side.
- Commands: `probes/g7_cdc.py --port /dev/cu.usbmodem14102 --tickle 0.5 --send ...` with `help`, `usb`, `stats`,
  `stats on|off`, `bt pair`, `bt forget`, `bt disc`. The port name depends on the USB socket.
- Never put the dongle in its bootloader on the Mac (CDC `boot`, report `0F 17 55 88`, or `crash` three times)
  while `g7-dev-cycle.sh` accepts any UBOOT device: it could write the controller image to the dongle.
- Left to do: reconnect test after the controller fix; button A and right stick Y maximum (235) re-check;
  Windows PC; `boot` and crash guard; then a final build that searches by itself when unpaired, and
  rumble/config back to the controller.

### Rumble forwarding (2026-12-25)

USB SET_REPORT report 3 with ≥ 5 payload bytes → BT HID output to the controller (`dg_bt_output`
in dg_bt.c, from c2-open-firmware; notes/23). Build e8c43e2d… (`DG_NO_SEARCH=1`), written over the
Pico with `dg.py write` (46 sectors, read back equal, pairing kept). First run: the controller
reconnected 12 s after the dongle booted; 4 output reports sent, 0 failed.

### XInput mode for Windows (2026-12-26, default build)

Goal: Windows games such as WoW: Forever take the gamepad as an Xbox 360 pad with no driver install.
Copied from the stock receiver and controller, which do the same thing (in stock dongle app.bin: interface
FF/5D/01 at 0x14b93, "XUSB10" at 0x14cb7, "MSFT100" at 0x13536), and from c2-open-firmware `gp_xinput_desc.c`.

- USB `3537:01AE`, three interfaces in this order:
  - 0, XInput: vendor class FF/5D/01, the stock 16-byte XUSB class descriptor, EP 0x82 IN and 0x02 OUT,
    interrupt, 32 B.
  - 1, HID: the unified descriptor minus the gamepad collection (bytes [74,154)), so mouse, keyboard,
    consumer and vendor. On EP 1.
  - then CDC.
- Windows picks its driver from MS OS 1.0 descriptors:
  - string 0xEE = "MSFT100" with vendor code 0x90;
  - vendor request 0x90 with wIndex 4 returns the extended compat ID "XUSB10" for interface 0, which
    binds Windows' own xusb22.
  - Windows asks for these only once per VID/PID/bcdDevice. If they ever change, bump bcdDevice.
- State report (20 B): `00 14`, buttons u16, LT, RT, LX LY RX RY s16 (+Y up), 6 zero bytes.
  - Mapped from the controller's report 1 in `dg_xi_encode`.
  - Share, L4/R4/L5/R5 and M have no XInput button: bind them in the workbench.
  - Newest wins: one report waits in the FIFO until the host collects it.
- Rumble OUT `00 08 00 big small` becomes the controller's 5-byte rumble report `03 00 00 big small`.
- `DG_HID_GAMEPAD=1 ./build.sh` builds the old single-HID receiver (`3537:01AC`), which has a gamepad that
  macOS can see.
- Checked from the Mac (`probes/xinput_read.py`: libusb, since macOS binds no driver to interface 0):
  - the 0xEE string and the compat ID come back as above;
  - CDC `usb` prints `XInput 3537:01ae ready 1`;
  - the controller links over BT as before.
- Bug found and fixed in the same session: the first report after USB set-up was 20 zero bytes, with no
  `00 14` header, sent before the controller had linked. `dg_xi` now starts as a neutral report.
  - Flashed build: slot `484feeae…d9a0`, app `42b5860a…0539`, 47 sectors written and read back equal,
    pairing kept.
  - The build before it (`b5164de8…`) had the bug.
- **Windows (cpc, 2026-12-26): works with no driver install.**
  - Device nodes:
    - MI_00 = "Xbox 360 Controller for Windows", class XnaComposite, service xusb22.
    - MI_01 = HID with mouse, keyboard, consumer and vendor collections.
    - MI_02 = usbser COM port.
    - Plus the usual IG_00 "HID-compliant game controller" that xusb22 adds for DirectInput.
  - `usbflags\353701AE0100` `osvc` = `01 90`: Windows read the MS OS descriptor with vendor code 0x90.
  - XInputGetState: user index 0, no disconnects in 4 min; LT/RT 0..255, LB, RB and the right stick
    seen. A and the left stick were checked through the same encoder on the Mac. D-pad, B/X/Y and
    Start/Back were not captured during the poll window.
  - Both triggers sat at 18–21 for the first 50 s, after repeated pulls, then fell to 0 (common-mode
    re-zero). That is the drift handled since by the single-trigger re-zero (notes/13).

### Builds

- `DG_NO_SEARCH=1 ./build.sh`: normal, but an unpaired receiver searches only on CDC `bt pair`.
- `./build.sh`: an unpaired receiver searches by itself, every 3 s.
- `DG_TEST_RESET_S=60 ./build.sh`: restarts itself after 60 s, never searches.

## Build check

`impl/g7pro-dongle/build-reference.sh <dir>` builds the unmodified C2 receiver in an isolated copy
(Docker, official x86 JieLi tools). The same steps passed by hand on 2026-12-22: app 192,744 B
(stock 247,164 B). Toolchain proof only, not flashable here.

## Plan and gates

1. DONE 2026-12-23. Enter the bootloader; two full 512 KB read-only dumps that match; hash and store read-only.
2. DONE. Way back without the app: USB_KEY through the plug, plus the two tested ways above.
3. DONE. G7 board port: layout, LED pins, crash-loop guard, `boot` command.
4. DONE for RID 1 (RID 3 also seen; 2 and 9 not exercised): accept our pad, forward to USB. Config and rumble back later.
5. Controller side: separate BT identity for the dongle, so PC and dongle pairings coexist.
   Controller half done differently (2026-12-23, notes/21): the rear mode switch (PC4 ADC) picks the
   pairing role; dongle side pages only the dongle's pairing, or is discoverable if there is none. Same BT
   address for both roles (the dongle matches by name). Mac side live-tested; dongle pairing not yet.
