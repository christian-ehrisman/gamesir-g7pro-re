# 10 — Pre-indexed JieLi BR23 SDK, UBOOT/LoaderV2 & Pico-PIO-USB Reference

Consult this file **before** searching `third_party/fw-AC63_BT_SDK/`,
`third_party/jl-uboot-tool/`, or `toolchains/`. It consolidates exact local file
paths, protocol wire formats, and hard BR23/RP2040 invariants discovered during
hardware bring-up.

---

## 1. Key Repository & Toolchain Paths

| Component | Exact Path | Notes |
|---|---|---|
| Custom G7 Pro firmware | `impl/g7pro-fw/` | `Makefile`, `ld/br23-g7pro.ld`, `src/core/`, `src/target/`, `src/sdk_usb/`, `src/sdk_bt/` |
| Pre-flash & build wrapper | `scripts/g7.sh` | `status`, `test`, `emu-test`, `preflight-flash`, `build`, `pack`, `image-check` |
| Standalone Pico BR23 flasher | `tools/pico-br23-flasher/` | `build.sh`, `CMakeLists.txt`, `src/`, `tools/g7p.py`, `tests/test_g7p_protocol.py` |
| Pico flasher wrapper | `scripts/pico-flash.sh` | `status`, `test`, `build`, `bootsel`, `info`, `stage`, `flash`, `clear`, `rekey` |
| Inline Pico `USB_KEY` tap | `tools/usbkey-pico/` | `usbkey-pico.ino`, `build/gp0-gp1/usbkey-pico.ino.uf2` (requires PC host on tapped bus) |
| JieLi AC63/AC695X SDK | `third_party/fw-AC63_BT_SDK/` | `cpu/br23/liba/*.a` (LLVM bitcode), `apps/hid/config/*.c`, `apps/common/device/usb/` |
| Cyclone 2 reference CFW | `third_party/c2-open-firmware/` | Apache-2.0 BR23 gamepad/dongle CFW: `boards/c2/`, `boards/dongle/`, `fw-re/mkufw.py` |
| FM-1 Transporter reference | `third_party/FM-1-transporter/` | MIT RP2040 `USB_KEY` + `Pico-PIO-USB` host for WL82 (`src/`, `docs/logs/`) |
| `jl-uboot-tool` + blobs | `third_party/jl-uboot-tool/` | `jluboottool.py`, `jltech/uboot.py`, `data/chips.yaml`, `data/usb-loaders.yaml`, `data/loaderblobs/usb/br23loader.bin` |
| pi32v2 clang/lld (macOS) | `toolchains/jl-toolchain/pi32v2/bin/` | `pi32v2-clang` (23.1.7), `pi32v2-ld.lld`, `pi32v2-nm`, `pi32v2-objdump` |
| Patched `pi32emu` | `cache/pi32emu-src/target/release/pi32emu` | Patch tracked at `probes/pi32emu-br23-irq.patch` against base `f672701` |
| RP2040 SDK & GCC (offline) | `toolchains/arduino15/packages/rp2040/` | `hardware/rp2040/6.5.0/pico-sdk` (2.3.1), `tools/pqt-gcc/5.0.0-9576866` (GCC 16.1) |
| `Pico-PIO-USB` (0.7.3) | `toolchains/arduino15/user/libraries/Pico-PIO-USB/` | Commit `b186e36` (0.7.3); commit `fe9133fc` (0.6.1) in git history |

---

## 2. BR23 / AC695X Target Invariants (Hard Hardware Rules)

Every item below caused a real boot hang, crash, or soft-brick when violated;
`scripts/g7.sh preflight-flash` (`impl/g7pro-fw/tools/emu_smoke.py`) enforces
items 1–6 automatically:

1. **Split User Boot Stack vs. Supervisor IRQ Stack (`ld/br23-g7pro.ld`, `startup.S`):**
   - UBOOT enters `_start` (`0x01E000C0`) in **user mode**. Hardware IRQ entry switches to `ssp` (`_cpu0_sstack_end`).
   - `_start` MUST set `ssp = _cpu0_sstack_end` and `sp = _cpu0_boot_stack_end` (`_cpu0_sstack_end - 0x400`). Sharing `sp == ssp` lets the first tick IRQ clobber active boot stack frames before `pvPortSwitch` assigns task `usp`.
2. **Boot Directly at the Final Clock (`PLL_BT_OSC`, 48 MHz since 2027-01-01) — Never Switch `sys` Clock After Tick/USB Init:**
   - Call `clk_early_init(G7_SYS_CLOCK_INPUT_PLL_BT_OSC, 24000000, G7_SYS_HZ)` in `g7_setup_arch()` (24 MHz until 2027-01-01; lsb stays 24 MHz at 48, see notes/30 for the SDK clock tree).
   - FreeRTOS programs `TTMR_PRD` once at scheduler start, and SDK `clk_set("sys", ...)` has an unseeded cache that triggers `hw_clock_switching` even at equal Hz. Guard any `clk_set("sys", hz)` with `if (clk_get("sys") != hz)`.
3. **Initialize SDK Log Mutex Early (`log_early_init(1024)` right after `memory_init()`):**
   - `sdfile_init()` / `syscfg_tools_init()` call `log_print()`, which blocks forever in `os_mutex_pend(&log_mutex, 0)` if `log_early_init()` was skipped.
4. **Strip `0x02xxxxxx` `.ram_code` Alias in `request_irq` and `xTaskCreate` (`src/target/sdk_wraps.c`):**
   - SDK bitcode links `.ram_code` at `0x02000000`, while hardware SRAM executes at `0x00000000`. Link with `--wrap=request_irq --wrap=xTaskCreate` and mask function pointers with `& 0x01FFFFFFu`.
5. **Library Link Order: `btctrler.a` MUST Precede `btstack.a`:**
   - `btctrler.a(ll_keys.c.o)` defines weak P-256 key hooks; `btstack.a(mesh_hci.c.o)` defines strong ones that drag in unresolved BLE Mesh symbols if `btstack.a` is scanned first.
6. **Recovery Safety Nets (`g7_enter_isp`, `.g7_noinit`, `g7_board_isp_combo`):**
   - `g7_enter_isp()` MUST live in `.volatile_ram_code` (`0x0200xxxx` SRAM) because `hw_mmu_disable()` unmaps XIP flash before `nvram_set_boot_state(2)` + `PWR_CON |= (1<<4)` reset.
   - `.g7_noinit` MUST sit outside `[_bss_start, _bss_end)` so CRT startup preserves crash-loop counts (`G7_GUARD_LIMIT = 3`, cleared after `300` scans ≈ 3 s).
   - `g7_board_isp_combo()` (`Home` = `PB11` low, `Menu/Options` = `PC7` low in phase 3 with `PA5` low) MUST call `g7_board_pins_init()` first so **`PA1` is driven output LOW** and **`PA14` + `PA13` are driven output HIGH** before sampling buttons (`PA1` high breaks both face-button reads and the `0x50` 24C64 I²C EEPROM).

---

## 3. JieLi BR23 `USB_KEY`, ROM `UBOOT1.00` & `LoaderV2` Protocol

### 3.1 Boot-ROM `USB_KEY` (`0x16EF`) Physical Layer
- **Signal:** Non-USB pre-attach synchronous serial bitstream on USB lines: **Polarity A** (`D+` = clock, `D-` = data), 16-bit word `0x16EF` MSB-first; data transitions while clock is low and is sampled on `D+` rising edge.
- **Timing modes:** Half-period `3 µs` (mode 1), `30 µs` (mode 2), or `10 µs` fallback (mode 3).
- **ACK & RC calibration:** BR23 ROM pulls `D-` low for ~1–2 ms, then enables its `1.5 kΩ` `D+` pull-up and calibrates its internal oscillator against **1 ms host SOF pulses** (`4 µs` SE0 pulses during pre-handoff, then real Full-Speed SOFs). Stopping 1 ms pulses before host reset causes ROM to abort to flash boot.
- **G7 Pro power-cycle quirk:** Battery-powered; unplugging USB-C does **not** reset the MCU. Press the **rear reset pinhole** (~1–2 s) to cut power, then **short-press Home/Logo** while the Pico is in `WAIT_KEY`.

### 3.2 Bulk-Only Transport (BOT) CDB Framing (`4c4a:2342`, `BR23` / `UBOOT1.00`)
- Standard USB MSC Bulk-Only Transport (`EP 0x01` OUT, `EP 0x81` IN, `maxpacket = 64`), `CFG_TUH_MSC = 0` (driven via raw `tuh_edpt_xfer` after a `1500 ms` post-mount delay and `INQUIRY`).
- Every vendor CDB is **16 bytes**: `cmd` (`uint16` big-endian) + `args`, padded with `0xFF`.
- `cmd_exec` (no payload stage): `16-byte` Data-IN where `resp[0..1]` echoes `cmd` big-endian, followed by `13-byte` CSW.

### 3.3 MengLi Cipher (`jl_crc_cipher`) & Single-Packet Loader Upload
- `jl_crc16`: CRC-16/XMODEM (`poly = 0x1021`, non-reflected).
- `jl_crc_cipher(buf, len)`: seeds `crc = jl_crc16("\xFF\xFF", 2, 0xFFFF)`, then for `i = 0..len-1` updates `crc = jl_crc16(&magic[i % 16], 1, crc)` (`magic = C3 CF C0 E8 CE D2 B0 AE C4 E3 A3 AC D3 F1 C1 D6`) and `buf[i] ^= (uint8_t)crc`.
- **Crucial BR23 ROM quirk (`memory-rw-mengli-crypt: yes`):**
  - ROM `UBOOT1.00` runs `jl_crc_cipher` **starting from `i = 0` on every individual `CMD_WRITE_MEMORY` (`0xFB06`) transfer**.
  - On disk, `br23loader.bin` (`11,264 B`) is pre-scrambled in **512-byte blocks** (`encryption: MengLi`, `block-size: 512`).
  - Sending raw 512 B transfers requires 8 back-to-back 64 B Full-Speed OUT packets. Instead, `tools/pico-br23-flasher/src/jieli_uboot.c` XOR-decrypts each 512 B block in RAM (`jl_crc_cipher(block, 512)`) to plaintext and calls `jl_rom_mem_write(0x12000 + off + sub, &block[sub], 64)` (which re-applies `jl_crc_cipher(..., 64)` + CRC16 per 64 B transfer). Every USB data stage is then a **single 64-byte packet**.

### 3.4 Command Summary

| Stage | Opcode | Name | Args (`cdb[2..]`) | Data Stage |
|---|---|---|---|---|
| ROM `UBOOT1.00` | `0xFB06` | `WRITE_MEMORY` | `addr` (u32 BE) + `len` (u16 BE) + `0x00` + `crc16(ciphered)` (u16 LE) | Data-OUT `len` B (MengLi-ciphered per transfer) |
| ROM `UBOOT1.00` | `0xFD07` | `READ_MEMORY` | `addr` (u32 BE) + `len` (u16 BE) | Data-IN `len` B (MengLi-ciphered per transfer) |
| ROM `UBOOT1.00` | `0xFB08` | `JUMP` | `addr=0x00012000` (u32 BE) + `arg=0x0001` (u16 BE) | Data-IN `16` B (`resp[0..1] == 0xFB08`) |
| `LoaderV2` | `0xFC14` | `GET_USB_BUFF_SIZE` | none | Data-IN `16` B (`resp[2..5]` u32 BE; BR23 = `256` B) |
| `LoaderV2` | `0xFC09` | `READ_KEY` | `0x00AC6900` (u32 BE) | Data-IN `16` B; reverse `resp[6..7]`, `jl_crc_cipher(2)`, u16 LE = `0x4317` |
| `LoaderV2` | `0xFC0A` | `GET_ONLINE_DEVICE` | none | Data-IN `16` B; `resp[2]` type (`3`), `resp[4..7]` u32 LE flash ID (`0x00CD7114`) |
| `LoaderV2` | `0xFB01` | `ERASE_SECTOR` | `addr` (u32 BE, 4 KiB aligned) | Data-IN `16` B |
| `LoaderV2` | `0xFB04` | `WRITE_FLASH` | `addr` (u32 BE) + `len` (u16 BE, `<=256`) + `0x00` + `crc16(plain)` (u16 LE) | Data-OUT `len` B (plaintext) |
| `LoaderV2` | `0xFD05` | `READ_FLASH` | `addr` (u32 BE) + `len` (u16 BE, `<=256` on BR23) | Data-IN `len` B (plaintext) |
| `LoaderV2` | `0xFC0C` | `RUN_APP` | `0x00000001` (u32 BE) | Data-IN `16` B (chip may reset before CSW) |

*Watchdog note:* `br23loader` resets the chip after ~3 s of inactivity; `jl_keepalive()` sends `0xFC0A` every `1000 ms` when idle.

---

## 4. `Pico-PIO-USB` & RP2040 Flasher Notes

- **Use pristine `Pico-PIO-USB 0.7.3` (`b186e36`), NOT `0.6.1` (`fe9133fc`) and NOT the 700 µs multi-xact patch:**
  - `0.7.3` has `TRANSACTION_MAX_RETRY = 3` (`ep->failed_count`), tolerating transient single-packet handshake glitches on bare jumper/breakout wiring; `0.6.1` aborts immediately on the first glitch (`0` retries).
  - Upstream 1-packet-per-1-ms-frame (`64 KB/s`) uploads `br23loader.bin` in `~0.18 s` and writes+verifies slot B (`428 KiB`) in `~14 s` without overwhelming BR23 ROM turnaround or `sof_timer` ISR budget.
- **Core 1 must NEVER block waiting for CDC0 DTR at boot:** Any multi-second boot sleep starves the BR23 ROM of 1 ms SOFs across watchdog host retries.
- **Dual CDC + BOOTSEL:** Always keep `ConsoleTap` active (`scripts/pico-flash.sh` does this by default); `1200`-baud line-coding on `CDC0` (`usb_device.c:tud_cdc_line_coding_cb`) triggers `rom_reset_usb_boot_extra` for zero-button UF2 updates via `scripts/pico-flash.sh bootsel`.
