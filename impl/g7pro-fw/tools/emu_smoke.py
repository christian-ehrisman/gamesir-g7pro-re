#!/usr/bin/env python3
"""Smoke-test the emulator firmware in pi32emu and assert live state.

Runs the emulator variant of the image with released-injected dummy key
words, parses the register summary and the requested memory dump, and checks:
  - emulator exit status 0 (halted at return address or step budget, no trap)
  - at least one IRQ was delivered
  - RTOS tick counter advanced
  - key scan ran, raw scan words match the injected --key1/--key2
  - debounced logical key mask is populated
  - PLED heartbeat toggled and its state matches the toggle count (time-based
    since 2027-01-01, every 1000 ms of jiffies; was every 100 scans)
  - crash-loop guard initialized (boot 1, run cleared after G7_STABLE_SCANS)
  - read-only EEPROM probe reports ABSENT with bounded I2C timeouts and no dump
  - USB CDC start is emulated as success without ever touching unmodeled MMIO
    (open_seen stays 0 because no host opens the port in the emulator)
  - g7_log task runs, queues the expected startup/key/guard lines into its ring
    and never drains them (port closed), with no dropped lines
  - g7_bt_start() autostarts only after the guard marks the boot stable
    (never before: early boot / USB-CDC recovery is not gated on the BT stack)
  - with --expect-isp-reason N, the UBOOT request marker was set to N
    (used for the Home+Options combo run)

Only the Python standard library is used.
"""
import argparse
import re
import subprocess
import sys

RING_SIZE = 4096
PORTA_BASE = 0x001E5000
XIP_ORIGIN = 0x01E000C0
APP_SLOT_MAX = 0x0005FA04
RAM_CODE_ORIGIN = 0x02000000
RAM_CODE_LIMIT = 0x02010000
MIN_STACK_HALF = 0x400


def nm_symbols(nm: str, elf: str) -> dict[str, int]:
    out = subprocess.check_output([nm, elf], text=True)
    syms: dict[str, int] = {}
    for line in out.splitlines():
        parts = line.split()
        if len(parts) >= 3 and parts[1] in "bBdDtTrRwWvVaA":
            try:
                syms[parts[2]] = int(parts[0], 16)
            except ValueError:
                pass
    return syms


def check_elf_invariants(syms: dict[str, int]) -> list[tuple[str, bool, str]]:
    """Verify linker/startup/recovery invariants on any target or emu ELF."""
    req = [
        "_start",
        "text_end",
        "_cpu0_sstack_begin",
        "_cpu0_boot_stack_end",
        "_cpu0_sstack_end",
        "_bss_start",
        "_bss_end",
        "_g7_noinit_begin",
        "_g7_noinit_end",
        "g7_enter_isp",
        "g7_setup_arch",
        "__wrap_request_irq",
        "__wrap_xTaskCreate",
        "log_mutex",
    ]
    missing = [s for s in req if s not in syms]
    if missing:
        return [("required safety symbols present", False, f"missing: {', '.join(missing)}")]

    start = syms["_start"]
    text_end = syms["text_end"]
    s_beg = syms["_cpu0_sstack_begin"]
    b_end = syms["_cpu0_boot_stack_end"]
    s_end = syms["_cpu0_sstack_end"]
    bss_s = syms["_bss_start"]
    bss_e = syms["_bss_end"]
    ni_s = syms["_g7_noinit_begin"]
    ni_e = syms["_g7_noinit_end"]
    isp = syms["g7_enter_isp"]

    return [
        (
            "XIP _start at 0x01E000C0 and text fits app slot",
            start == XIP_ORIGIN and start < text_end <= XIP_ORIGIN + APP_SLOT_MAX,
            f"_start={start:#x} text_end={text_end:#x} limit={XIP_ORIGIN + APP_SLOT_MAX:#x}",
        ),
        (
            "split boot stack vs supervisor IRQ stack (>=0x400 each)",
            s_beg < b_end < s_end
            and (b_end - s_beg) >= MIN_STACK_HALF
            and (s_end - b_end) >= MIN_STACK_HALF,
            f"sstack=[{s_beg:#x},{s_end:#x}) boot_end={b_end:#x}",
        ),
        (
            ".g7_noinit crash-loop state outside .bss and non-empty",
            bss_s <= bss_e <= ni_s < ni_e,
            f"bss=[{bss_s:#x},{bss_e:#x}) noinit=[{ni_s:#x},{ni_e:#x})",
        ),
        (
            "g7_enter_isp in SRAM .ram_code (safe across hw_mmu_disable)",
            RAM_CODE_ORIGIN <= isp < RAM_CODE_LIMIT,
            f"g7_enter_isp={isp:#x}",
        ),
        (
            "SRAM alias wrappers (__wrap_request_irq/__wrap_xTaskCreate) linked",
            syms["__wrap_request_irq"] >= XIP_ORIGIN
            and syms["__wrap_xTaskCreate"] >= XIP_ORIGIN,
            f"irq={syms['__wrap_request_irq']:#x} task={syms['__wrap_xTaskCreate']:#x}",
        ),
    ]


# SRAM .ram_code functions allowed to name an XIP flash address: none of them
# runs between the SDK's enter_spi_code()/exit_spi_code(), when flash is not
# mapped and any XIP access stalls the CPU until the watchdog (notes/27).
RAM_CODE_FLASH_REF_OK = {
    "g7_enter_isp": "0x01E1FFFF is a register value, not a load",
    "os_current_task": "RTOS helper, never called with the SFC suspended",
    "prvIdleTask": "idle task wdt_time table, never called with the SFC suspended",
}


def check_ram_code_flash_refs(objdump: str, elf: str, text_end: int) -> tuple[str, bool, str]:
    """No .ram_code function may materialise an XIP .text/.rodata address."""
    out = subprocess.check_output([objdump, "-d", elf], text=True)
    fn, in_ram, bad = None, False, {}
    for line in out.splitlines():
        m = re.match(r"^([0-9a-f]{8}) <(.+)>:", line)
        if m:
            addr = int(m.group(1), 16)
            if not m.group(2).startswith(".L"):
                fn = m.group(2)
            in_ram = RAM_CODE_ORIGIN <= addr < RAM_CODE_LIMIT
            continue
        if not in_ram or fn in RAM_CODE_FLASH_REF_OK:
            continue
        for imm in re.findall(r"= (0x[0-9a-fA-F]+|-?\d+)\b", line):
            v = int(imm, 0) & 0xFFFFFFFF
            if XIP_ORIGIN <= v < text_end:
                bad.setdefault(fn, set()).add(v)
    detail = "; ".join(f"{f}: {', '.join(hex(v) for v in sorted(vs))}"
                       for f, vs in sorted(bad.items())) or "none"
    return ("SRAM .ram_code never loads XIP flash (SDK flash routines suspend the SFC)",
            not bad, f"flash refs: {detail}")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("elf")
    ap.add_argument("emulator", nargs="?")
    ap.add_argument("--nm", required=True)
    ap.add_argument(
        "--elf-check-only",
        action="store_true",
        help="verify static ELF safety invariants without running pi32emu",
    )
    # At 24 MHz with TICK_DIV=100 the tick fires 4x as often per emulated
    # instruction as at the old 96 MHz clock; the crash-loop guard needs
    # ~7.5M steps for 300 scans and the log task's stable line (2026-12-22:
    # more console/log-task work pushed it past 7.5M; 9M leaves margin;
    # 2026-12-25: power + rumble ticks landed exactly on 300 scans at 9M,
    # so 10M; 2026-12-31: app-loop section timers (CDC `ble`) left 289 scans
    # at 10M, so 11M).
    ap.add_argument("--steps", type=int, default=11_000_000)
    # Home (bit18) + Options (bit20) clear: the early UBOOT combo check would
    # otherwise enter the bootloader before the scheduler starts.  Trigger-stop
    # switches (bits 29/30) clear too: with M (bit22) set they would fire the
    # M + LT/RT hair-trigger toggle (real idle scan is 0x00000000).
    ap.add_argument("--key1", type=lambda s: int(s, 0), default=0x116BCFFF)
    ap.add_argument("--key2", type=lambda s: int(s, 0), default=0x3)
    ap.add_argument("--min-ticks", type=int, default=100)
    ap.add_argument("--expect-isp-reason", type=int, default=None,
                    help="check g7_isp_reason after an early UBOOT trigger")
    ap.add_argument("--objdump", default=None,
                    help="also check that .ram_code never references XIP flash")
    args = ap.parse_args()

    syms = nm_symbols(args.nm, args.elf)
    elf_checks = check_elf_invariants(syms)
    if args.objdump and "text_end" in syms:
        elf_checks.append(check_ram_code_flash_refs(args.objdump, args.elf, syms["text_end"]))
    if args.elf_check_only:
        failed = [c for c in elf_checks if not c[1]]
        for name, ok, val in elf_checks:
            print(f"  {'ok  ' if ok else 'FAIL'} {name}: {val}")
        print(f"elf-safety-check ({args.elf}): {'PASS' if not failed else 'FAIL'}")
        return 0 if not failed else 1
    if not args.emulator:
        print("emu-test: emulator path required unless --elf-check-only is set", file=sys.stderr)
        return 2
    needed = [
        "xTickCount",
        "g7_key1_raw",
        "g7_key2_raw",
        "g7_key1_changed",
        "g7_key1_logical",
        "g7_key_scan_count",
        "g7_pled_state",
        "g7_pled_toggles",
        "g7_boot_run",
        "g7_boot_count",
        "g7_boot_rst_src",
        "g7_guard_cleared",
        "g7_isp_reason",
        "g7_eeprom_status",
        "g7_eeprom_init_rc",
        "g7_eeprom_present",
        "g7_eeprom_sensor_ok",
        "g7_eeprom_sensor_word",
        "g7_eeprom_sensor_sentinel",
        "g7_eeprom_dump_ok",
        "g7_eeprom_dump_len",
        "g7_iic_timeouts",
        "g7_usb_started",
        "g7_usb_rc",
        "g7_usb_open_seen",
        "g7_log_ring",
        "g7_log_head",
        "g7_log_tail",
        "g7_log_dropped",
        "g7_log_task_created",
        "g7_log_task_rc",
        "g7_log_task_ticks",
        "g7_log_flush_calls",
        "g7_bt_started",
        "g7_jam_count",
        "g7_jam_active",
    ]
    missing = [s for s in needed if s not in syms]
    if missing:
        print(f"emu-test: missing symbols: {', '.join(missing)}", file=sys.stderr)
        return 1

    # Request each exported word separately so symbol layout/order cannot
    # break the smoke test.  The log ring is requested as a whole.
    words = {s: syms[s] for s in needed if s != "g7_log_ring"}
    if "g7_jam_last" in syms:   # struct g7_jam: kind, t0, dur, state, ...
        for i, f in enumerate(("kind", "t0", "dur", "state", "ctl_n",
                               "ctl_last", "resets", "txcsr", "ring", "ticks")):
            words[f"jam_{f}"] = syms["g7_jam_last"] + 4 * i

    cmd = [
        args.emulator,
        args.elf,
        "--steps", str(args.steps),
        "--grow",
        "--regs",
        "--key1", f"0x{args.key1:08x}",
        "--key2", f"0x{args.key2:x}",
    ]
    ranges = [f"0x{addr:x}:0x4" for addr in sorted(set(words.values()))]
    ranges.append(f"0x{syms['g7_log_ring']:x}:0x{RING_SIZE:x}")
    ranges.append(f"0x{PORTA_BASE:x}:0x10")
    for r in ranges:
        cmd += ["--mem", r]
    proc = subprocess.run(cmd, text=True, stdout=subprocess.PIPE,
                          stderr=subprocess.STDOUT)
    out = proc.stdout
    if proc.returncode != 0:
        sys.stderr.write(out)
        print(f"emu-test: FAIL emulator exited {proc.returncode} (trap)",
              file=sys.stderr)
        return 1

    m = re.search(r"^\s*irqs\s+(\d+)", out, re.M)
    if not m:
        sys.stderr.write(out)
        print("emu-test: FAIL could not parse IRQ count", file=sys.stderr)
        return 1
    irqs = int(m.group(1))

    mem: dict[int, int] = {}
    for line in out.splitlines():
        mm = re.match(r"^\s*([0-9a-fA-F]{8})\s+((?:[0-9a-fA-F]{2}\s*)+)$", line)
        if not mm:
            continue
        addr = int(mm.group(1), 16)
        for i, b in enumerate(mm.group(2).split()):
            mem[addr + i] = int(b, 16)

    def u8(addr: int) -> int:
        if addr not in mem:
            raise KeyError(addr)
        return mem[addr]

    def u32(addr: int) -> int:
        if any((addr + i) not in mem for i in range(4)):
            raise KeyError(addr)
        return sum(mem[addr + i] << (8 * i) for i in range(4))

    try:
        v = {name: u32(addr) for name, addr in words.items()}
        ring_base = syms["g7_log_ring"]
        ring = bytes(u8(ring_base + i) for i in range(RING_SIZE))
        porta_out = u32(PORTA_BASE + 0x0)
        porta_dir = u32(PORTA_BASE + 0x8)
        porta_die = u32(PORTA_BASE + 0xC)
    except KeyError as e:
        sys.stderr.write(out)
        print(f"emu-test: FAIL missing memory dump at {e}", file=sys.stderr)
        return 1

    ticks = v["xTickCount"]
    key1_raw = v["g7_key1_raw"]
    key2_raw = v["g7_key2_raw"]
    key1_changed = v["g7_key1_changed"]
    key1_logical = v["g7_key1_logical"]
    scans = v["g7_key_scan_count"]
    pled = v["g7_pled_state"]
    boot_run = v["g7_boot_run"]
    boot_count = v["g7_boot_count"]
    boot_rst = v["g7_boot_rst_src"]
    guard_cleared = v["g7_guard_cleared"]
    isp_reason = v["g7_isp_reason"]

    if args.expect_isp_reason is not None:
        combo_pin_mask = (1 << 1) | (1 << 5) | (1 << 13) | (1 << 14)
        combo_out_want = (1 << 13) | (1 << 14)  # PA13=1, PA14=1, PA1=0, PA5=0
        checks = list(elf_checks) + [
            ("early UBOOT request reason", isp_reason == args.expect_isp_reason,
             f"{isp_reason} (want {args.expect_isp_reason})"),
            ("guard boot count", boot_count == 1, boot_count),
            ("guard run count cleared before ISP", boot_run == 0, boot_run),
            ("combo PORTA setup (PA1=0, PA5=0, PA13=1, PA14=1 outputs)",
             (porta_dir & combo_pin_mask) == 0
             and (porta_die & combo_pin_mask) == combo_pin_mask
             and (porta_out & combo_pin_mask) == combo_out_want,
             f"out={porta_out:#06x} dir={porta_dir:#06x} die={porta_die:#06x}"),
        ]
        failed = [c for c in checks if not c[1]]
        for name, ok, val in checks:
            print(f"  {'ok  ' if ok else 'FAIL'} {name}: {val}")
        print(f"emu-test: {'PASS' if not failed else 'FAIL'} "
              f"(isp_reason={isp_reason}, boot_count={boot_count}, "
              f"boot_run={boot_run})")
        return 0 if not failed else 1

    head = v["g7_log_head"]
    tail = v["g7_log_tail"]
    ring_bytes = bytes(
        ring[(tail + i) % RING_SIZE] for i in range(max(0, head - tail))
    )
    required_log_lines = [
        b"g7pro Stage-1 bring-up",
        b"boot: rst_src=0x0 boots=1 run=1",
        b"guard: magic=0x67375001 cleared=0",
        b"eeprom: status=3 init_rc=0 present=0 timeouts=",
        b"eeprom: sensor=00 00 00 sentinel=0",
        b"usb: started=1 rc=0 open=0",
        b"crash: none",
        b"bt: autostart after guard-stable (btauto 0 to disable)",
        b"keys: raw1=116bcfff raw2=3 changed=00000000",
        b"keys: accepted=116bcfff logical=c003afff",
        b"guard: stable after 300 scans",
    ]
    log_ok = (head > 0 and tail == 0 and v["g7_log_dropped"] == 0
              and v["g7_log_task_created"] == 1 and v["g7_log_task_rc"] == 0
              and v["g7_log_task_ticks"] > 0
              and v["g7_log_flush_calls"] > 0
              and all(line in ring_bytes for line in required_log_lines))

    pled_toggles = v["g7_pled_toggles"]
    expected_pled = 1 if pled_toggles % 2 == 0 else 0   # starts on (1), first toggle at once
    board_pin_mask = (1 << 1) | (1 << 14)
    checks = list(elf_checks) + [
        ("PORTA board power/rail pins (PA1=0, PA14=1 outputs)",
         (porta_dir & board_pin_mask) == 0
         and (porta_out & board_pin_mask) == (1 << 14),
         f"out={porta_out:#06x} dir={porta_dir:#06x}"),
        ("irqs > 0", irqs > 0, irqs),
        (f"xTickCount >= {args.min_ticks}", ticks >= args.min_ticks, ticks),
        ("key1_raw matches --key1", key1_raw == args.key1, hex(key1_raw)),
        ("key2_raw matches --key2", key2_raw == args.key2, hex(key2_raw)),
        ("key scan ran", scans > 0, scans),
        ("debounced logical mask non-zero", key1_logical != 0, hex(key1_logical)),
        ("PLED heartbeat", pled_toggles >= 1 and pled == expected_pled,
         f"{pled} after {pled_toggles} toggles (want {expected_pled}, >= 1 toggle)"),
        ("guard boot count", boot_count == 1, boot_count),
        ("guard run cleared after stable scans", guard_cleared == 1 and boot_run == 0,
         f"cleared={guard_cleared} run={boot_run}"),
        ("no early UBOOT request", isp_reason == 0, isp_reason),
        ("BT autostart only after guard-stable",
         v["g7_bt_started"] == (1 if guard_cleared == 1 else 0)
         and (v["g7_bt_started"] == 0
              or (b"guard: stable after" in ring_bytes
                  and b"btstart: calling" in ring_bytes
                  and ring_bytes.index(b"guard: stable after")
                  < ring_bytes.index(b"btstart: calling"))),
         f"started={v['g7_bt_started']} cleared={guard_cleared}"),
        ("EEPROM status ABSENT", v["g7_eeprom_status"] == 3,
         v["g7_eeprom_status"]),
        ("EEPROM iic init_rc 0", v["g7_eeprom_init_rc"] == 0,
         v["g7_eeprom_init_rc"]),
        ("EEPROM not present", v["g7_eeprom_present"] == 0,
         v["g7_eeprom_present"]),
        ("EEPROM sensor read skipped",
         v["g7_eeprom_sensor_ok"] == 0 and v["g7_eeprom_sensor_word"] == 0
         and v["g7_eeprom_sensor_sentinel"] == 0,
         f"ok={v['g7_eeprom_sensor_ok']} word={v['g7_eeprom_sensor_word']:#x} "
         f"sentinel={v['g7_eeprom_sensor_sentinel']}"),
        ("EEPROM full dump skipped",
         v["g7_eeprom_dump_ok"] == 0 and v["g7_eeprom_dump_len"] == 0,
         f"ok={v['g7_eeprom_dump_ok']} len={v['g7_eeprom_dump_len']}"),
        ("EEPROM I2C wait timed out", v["g7_iic_timeouts"] >= 1,
         v["g7_iic_timeouts"]),
        ("USB CDC emulated start", v["g7_usb_started"] == 1 and v["g7_usb_rc"] == 0,
         f"started={v['g7_usb_started']} rc={v['g7_usb_rc']}"),
        ("USB CDC port never opened in emulator", v["g7_usb_open_seen"] == 0,
         v["g7_usb_open_seen"]),
        ("console-health monitor saw no jam (log task kept looping)",
         v["g7_jam_count"] == 0 and v["g7_jam_active"] == 0,
         f"jams={v['g7_jam_count']} active={v['g7_jam_active']} last: "
         f"kind={v.get('jam_kind')} t0={v.get('jam_t0')} dur={v.get('jam_dur')} "
         f"ticks={v.get('jam_ticks')} ring={v.get('jam_ring')}"),
        ("log task created and running",
         v["g7_log_task_created"] == 1 and v["g7_log_task_rc"] == 0
         and v["g7_log_task_ticks"] > 0 and v["g7_log_flush_calls"] > 0,
         f"created={v['g7_log_task_created']} rc={v['g7_log_task_rc']} "
         f"task_ticks={v['g7_log_task_ticks']} "
         f"flush_calls={v['g7_log_flush_calls']}"),
        ("log ring queued expected lines without drops", log_ok,
         f"head={head} tail={tail} dropped={v['g7_log_dropped']}"),
    ]
    failed = [c for c in checks if not c[1]]
    for name, ok, val in checks:
        print(f"  {'ok  ' if ok else 'FAIL'} {name}: {val}")
    if not log_ok:
        print("  log ring contents:", repr(ring_bytes[:600]))
    print(f"emu-test: {'PASS' if not failed else 'FAIL'} "
          f"(ticks={ticks}, irqs={irqs}, scans={scans}, "
          f"key1_changed={key1_changed}, boot_rst={boot_rst:#x}, "
          f"log_head={head}, log_task_ticks={v['g7_log_task_ticks']})")
    return 0 if not failed else 1


if __name__ == "__main__":
    sys.exit(main())
