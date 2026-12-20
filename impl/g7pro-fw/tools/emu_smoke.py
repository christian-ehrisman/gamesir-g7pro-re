#!/usr/bin/env python3
"""Smoke-test the emulator firmware in pi32emu and assert live state.

Runs the emulator variant of the image with released-injected dummy key
words, parses the register summary and the requested memory dump, and checks:
  - emulator exit status 0 (halted at return address or step budget, no trap)
  - at least one IRQ was delivered
  - RTOS tick counter advanced
  - key scan ran, raw scan words match the injected --key1/--key2
  - debounced logical key mask is populated
  - PLED heartbeat matches the scan count formula (toggles every 100 scans)
  - crash-loop guard initialized (boot 1, run cleared after G7_STABLE_SCANS)
  - read-only EEPROM probe reports ABSENT with bounded I2C timeouts and no dump
  - USB CDC start is emulated as success without ever touching unmodeled MMIO
    (open_seen stays 0 because no host opens the port in the emulator)
  - g7_log task runs, queues the expected startup/key/guard lines into its ring
    and never drains them (port closed), with no dropped lines
  - with --expect-isp-reason N, the UBOOT request marker was set to N
    (used for the Home+Options combo run)

Only the Python standard library is used.
"""
import argparse
import re
import subprocess
import sys

RING_SIZE = 4096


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


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("elf")
    ap.add_argument("emulator")
    ap.add_argument("--nm", required=True)
    # At 24 MHz with TICK_DIV=100 the tick fires 4x as often per emulated
    # instruction as at the old 96 MHz clock; the crash-loop guard needs
    # ~6M steps for 300 scans and the log task's stable line.
    ap.add_argument("--steps", type=int, default=7_500_000)
    # Home (bit18) + Options (bit20) clear: the early UBOOT combo check would
    # otherwise enter the bootloader before the scheduler starts.
    ap.add_argument("--key1", type=lambda s: int(s, 0), default=0x716BCFFF)
    ap.add_argument("--key2", type=lambda s: int(s, 0), default=0x3)
    ap.add_argument("--min-ticks", type=int, default=100)
    ap.add_argument("--expect-isp-reason", type=int, default=None,
                    help="check g7_isp_reason after an early UBOOT trigger")
    args = ap.parse_args()

    syms = nm_symbols(args.nm, args.elf)
    needed = [
        "xTickCount",
        "g7_key1_raw",
        "g7_key2_raw",
        "g7_key1_changed",
        "g7_key1_logical",
        "g7_key_scan_count",
        "g7_pled_state",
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
    ]
    missing = [s for s in needed if s not in syms]
    if missing:
        print(f"emu-test: missing symbols: {', '.join(missing)}", file=sys.stderr)
        return 1

    # Request each exported word separately so symbol layout/order cannot
    # break the smoke test.  The log ring is requested as a whole.
    words = {s: syms[s] for s in needed if s != "g7_log_ring"}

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
        checks = [
            ("early UBOOT request reason", isp_reason == args.expect_isp_reason,
             f"{isp_reason} (want {args.expect_isp_reason})"),
            ("guard boot count", boot_count == 1, boot_count),
            ("guard run count cleared before ISP", boot_run == 0, boot_run),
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
        b"keys: raw1=716bcfff raw2=3 changed=00000000",
        b"keys: accepted=716bcfff logical=c00fafff",
        b"guard: stable after 300 scans",
    ]
    log_ok = (head > 0 and tail == 0 and v["g7_log_dropped"] == 0
              and v["g7_log_task_created"] == 1 and v["g7_log_task_rc"] == 0
              and v["g7_log_task_ticks"] > 0
              and v["g7_log_flush_calls"] > 0
              and all(line in ring_bytes for line in required_log_lines))

    expected_pled = 1 if (scans // 100) % 2 == 0 else 0
    checks = [
        ("irqs > 0", irqs > 0, irqs),
        (f"xTickCount >= {args.min_ticks}", ticks >= args.min_ticks, ticks),
        ("key1_raw matches --key1", key1_raw == args.key1, hex(key1_raw)),
        ("key2_raw matches --key2", key2_raw == args.key2, hex(key2_raw)),
        ("key scan ran", scans > 0, scans),
        ("debounced logical mask non-zero", key1_logical != 0, hex(key1_logical)),
        ("PLED heartbeat", pled == expected_pled, f"{pled} (want {expected_pled})"),
        ("guard boot count", boot_count == 1, boot_count),
        ("guard run cleared after stable scans", guard_cleared == 1 and boot_run == 0,
         f"cleared={guard_cleared} run={boot_run}"),
        ("no early UBOOT request", isp_reason == 0, isp_reason),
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
