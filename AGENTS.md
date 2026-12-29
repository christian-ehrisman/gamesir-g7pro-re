# Reverse-engineering workspace — agent instructions

This is a reverse-engineering workspace set up per the *LLM assisted reverse engineering* workflow
(https://www.slowchronicle.com/posts/llm-assisted-reverse-engineering). Point the agent at the
artifact under `binaries/` (or a path) and follow the process below.

## Skills available

| skill | use |
|---|---|
| `ghidra-decompile` | Ghidra 12.2 headless + GhidraMCP 7.2.0 bridge: targeted decompile, xrefs, vtables/RTTI, Java research scripts |
| `kuna-decompiler` | Fast CLI decompilation (`kuna decompile`, `kuna decompile-project`, `kuna functions`, `kuna xrefs`, `kuna strings`) |
| `hypothesis-debugging` | When stuck: one testable hypothesis at a time, logged in `HYPOTHESES.csv`, proved or disproved by one definitive experiment |
| `grill-me` / `grilling` | Interview the user before starting when requirements, target behaviour, or constraints are unclear |
| `g7pro-build-chain` | Use for **any** GameSir G7 Pro / JieLi AC695X BR23 firmware work here: host tests, pi32v2 cross-build, pre-flash gate, pi32d/pi32emu/pi32fw, stock image analysis, BR23 UBOOT dump/flash via the Alpine VM or `cpc` |
| `pico-br23-flasher` | Use for **any** standalone Raspberry Pi Pico / RP2040 BR23 `USB_KEY` recovery & UBOOT/LoaderV2 flasher work (`scripts/pico-flash.sh`, `tools/pico-br23-flasher/`, `g7p.py`, BOOTSEL UF2 updates, `info` loader smoke test, dual CDC0/CDC1 logs) |
| `g7-config` | Change or look up the controller's button bindings, shift layers, turbo/latch, gyro settings and macros (M1-M8) from plain requests, over USB: `scripts/g7.sh config` (`vocab`, `show`, `plan`, `apply`, `undo`, `history`, `try`) (`tools/g7-config/`). Every plan is checked by the firmware's own parser and simulated on its button engine and macro player (`impl/g7pro-fw/tools/cfgsim.c`) before the user approves it; `try` then presses the input inside the real controller (CDC `cfg press`, output kept off the host) and compares with the simulation |

Prompt for grilling: *"Use skill /grill-me to ask me up to 5 questions whose answers are crucial for your further progress. Ask only one question at a time."*
(If `/grill-me` is not exposed as a slash command, say "use the grilling skill".)

## G7 Pro build chain (project-specific)

- Read/use skill `g7pro-build-chain` (`.claude/skills/g7pro-build-chain/SKILL.md`)
  for all firmware build/test/disassembly/flashing work, and read
  `notes/10-sdk-and-uboot-reference.md` before searching `third_party/fw-AC63_BT_SDK/`
  or `third_party/jl-uboot-tool/`.
- Setup: `scripts/setup-env.sh` (idempotent), then `source scripts/env.sh`.
- Stable entrypoint: **`scripts/g7.sh`** — `status`, `test`, `emu-test`,
  `preflight-flash`, `bt-link-check`, `build`, `pack`, `image-check`, `disasm`,
  `emu`, `vm-build`, `vm-run`, `vm-dump`, `vm-write`, `vm-reset`.
- Host tests: `scripts/g7.sh test`; cross-build: `scripts/g7.sh build`;
  mandatory pre-flash gate + pack: **`scripts/g7.sh preflight-flash`** (and
  `scripts/g7.sh pack`, which enforces `pre-flash-check` automatically).
- UBOOT mode: hold **Xbox/Logo + Menu** while powering on (rear pinhole off ->
  short Home+Menu press) -> USB `4c4a:2342` "BR23 UBOOT1.00". Note: the G7 Pro
  is battery-powered; unplugging USB-C alone does **not** reset the MCU.
- Full backup at `binaries/g7pro-official/backups/controller-v255-full-flash.bin`
  (sha256 `e158b1b4f264257bd62555f9d53393661d88e289457e773868d870e3f640bc16`).
- **Hard Pre-Flash Safety Gate (never skip before any live controller write):**
  1. Verify stock backup SHA-256 (`e158b1b4…bc16`); never cross-flash controller
     and dongle firmware; only write the app slots — slot B `[0x86000, 0xFC000)`
     via UBOOT (`dev-cycle`/`flash.sh`, which then zeroes slot A's first sector
     `[0x11000, 0x12000)` so B is the only bootable slot), slot A
     `[0x11000, 0x86000)` only through the firmware's two-slot updater
     (`ota`, `include/g7_ota.h`, notes/27; user decision 2026-12-29) — never
     touch boot chain `[0, 0x11000)`, VM (`0xFC000`), BTIF (`0xFE000`), or
     `key_mac` (`0xFF000`).
  2. Run `scripts/g7.sh preflight-flash` (passes ASan/UBSan host tests, both
     `pi32emu` normal + `Home+Options` ISP combo runs with `PORTA` `PA1=0`/
     `PA14=1` MMIO checks, target `g7pro.elf` split-stack/`.ram_code`/`.g7_noinit`
     invariants, and `image-check` roundtrip).
  3. Confirm a working live recovery path exists *before* writing (`CDC boot` or
     live-tested `Home+Menu` on running firmware, or non-destructive
     `scripts/pico-flash.sh info` returning `key=4317 type=3 id=CD7114` via the
     Pico `USB_KEY` adapter).
- **Physical-compensation register (`notes/16-physical-compensation-register.md`):** every value that
  exists because of physical reality (measured rest/travel, drift handling, dead zones, anti-snapback,
  glitch filters, baud/clock, calibration records and their stored values, human-factor timings like
  combo holds and timeouts) must have a row there: value · where · basis · revisit if. Add or update
  the row in the same change that adds or changes the value.
- **EEPROM (24C64 on I²C PB4/PB6) write rule:** full backup
  `binaries/g7pro-official/backups/controller-eeprom-24c64-20261221.bin` (sha256
  `afc0314dbe6af9d5bab6559661849ba6e366f8042e94113ddfda4f0c1c175f3d`). Custom firmware may write
  **only `0x0C00–0x15FF`, `0x1C00–0x1EFF`** (workbench config blob, `include/g7_eemap.h`, notes/18; approved 2026-12-22, blank in the backup) **and `0x1F00–0x1FFF`** (pairing records `0x1F00–0x1F7F`, `include/g7_lkrec.h`; trigger record `0x1F80`, `include/g7_trigger.h`; stick record `0x1FA0`, `include/g7_stick.h`) via `g7_eeprom_write_page()`,
  which hard-refuses anything else (live self-test: CDC `eewguard` must print PASS). Stock data
  (profiles `0x0000–0x0BFF`, `0x1600–0x18FF` incl. sensor record `0x1840`, BT data `0x1A00–0x1BFF`)
  is never written. After EEPROM-write changes, re-dump and diff against the backup.
- **Default iterate loop (Mac-only, no Pico):** `scripts/g7.sh dev-cycle [--cmd btstart] [--cmd bt]`
  (preflight -> CDC `boot` -> guarded slot-B write + full read-back verify vs image/stock ->
  firmware -> CDC commands; log in `$TMPDIR/opencode/g7-dev-*.log`). Use the Pico only if it
  fails; ask the user for pinhole/Home only when the controller is neither in firmware nor UBOOT
  (dev-cycle exit 5).
- **Autonomy (user decision 2026-12-24):** the user has delegated firmware decisions. Make
  controller/dongle firmware changes, flashes and live tests on your own judgement without asking
  for approval, including unattended. Ask the user only for physical actions (cables, buttons,
  pinhole, Pico wiring) or for real preference choices. The hard safety gate above, the EEPROM
  write rule and never writing the boot chain/VM/BTIF/`key_mac` still apply: they are
  engineering guards, not approval steps.
- **Recovery path (change with care, no approval needed):** early boot (`startup.S`, `crt_init.c`,
  `g7_guard_boot`/`g7_setup_arch`, USB/CDC bring-up and console, the CDC `boot` command /
  `g7_request_isp`, Home+Options combo, the always-on 4 s watchdog fed only from the app_core
  loop) is what keeps `dev-cycle` working. Change it only when the change is the fix (e.g. a
  console bug), one change at a time, with `preflight-flash` passing (incl. the emulated
  Home+Options ISP run) and an independent recovery route confirmed first (Pico `info` or the
  power-on Xbox+Menu UBOOT combo); verify CDC `boot` live right after flashing. Keep BT/SDK
  experiments behind `btstart` (or another explicit CDC command), not on the boot path.
- **BT autostart (production behaviour):** BT starts from app_core only after the guard-stable mark
  (~3 s), never earlier. Skipped once (logged `bt: autostart skipped (reason=…)`) when the previous
  boot's BT session ended in a WDT reset, crash, or a `g7_bt_start()` that never returned; CDC
  `btauto 0|1` disables/enables (kept across soft/WDT resets, power-off re-enables). All start paths
  use `G7_BT_SKIP_DEFAULT` (skips `sdfile_init`, which never returns). Home press while not
  connected pages the last paired host. New BT experiments still need their own CDC gate.
- **G7 Pro Browser Workbench & Visual Input Prompt HUD (`tools/g7-workbench/index.html`):**
  - Launch in Chrome (`WebHID` + `WebSerial` + `Gamepad API`): **`scripts/g7.sh ui`** (serves on `http://127.0.0.1:8765/index.html` so Chrome enables `navigator.hid` and `navigator.serial`).
  - Also installed on the Windows PC `cpc` (Start menu/Desktop "G7 Workbench", Edge app window; scheduled task "G7 Workbench server" on 127.0.0.1:8765 at logon). **Re-run `scripts/g7-ui-cpc.sh` after workbench changes** (copies + verifies by sha256; ssh with the key file, not the 1Password agent).
  - **When asking the user to press buttons, sweep triggers, or rotate sticks** (for calibration, `stick trace`, button-mapping verification, etc.), launch the visual step-by-step operator prompt banner with:
    `scripts/g7.sh ui-prompt "rotate the sticks twice then A and then B"`
    (or call `window.g7Bench.prompt("...")` if driving the tab). The HUD highlights the target buttons/sticks/triggers in cyan on the controller schematic and verifies completion live from WebHID / Gamepad / WebSerial CDC telemetry (`trigcal:` / `stickcal:` log lines also auto-trigger the HUD). Spec: `notes/12-ui-ux-workbench-spec.md`.
- For Windows `cpc` work in T3 Code use the `cpc` environment via
  `delegate_task` (`target.environmentId` `9fcc5c08-780f-4a6e-8daf-289bc1d5a7d8`);
  `jl-uboot-tool` is staged at `C:\Users\chris\AppData\Local\Temp\jl-uboot-tool\`.
- Details: `notes/06-macos-toolchain-and-env.md`, `notes/10-sdk-and-uboot-reference.md`,
  `impl/flash-vm/README.md`.

## Pico BR23 standalone recovery & flasher

- Read/use skill `pico-br23-flasher` (`.claude/skills/pico-br23-flasher/SKILL.md`)
  whenever building, updating, testing, or running the Raspberry Pi Pico
  `USB_KEY` (`0x16EF`) + `Pico-PIO-USB` BR23 updater (`tools/pico-br23-flasher/`).
- Stable entrypoint: **`scripts/pico-flash.sh`** — `status`, `test`, `build`,
  `bootsel`, `ping`, `info`, `stage`, `flash`, `clear`, `rekey` (automatically
  tees CDC0 console logs to `$TMPDIR/opencode/g7p-*.log`).
- Hardware invariants: Pico USB-A adapter `GP0=D+`, `GP1=D-`, `pin40=VBUS`,
  `pin38=GND`; `CDC0` = log + `1200`-baud BOOTSEL reset, `CDC1` = protocol;
  `br23loader.bin` sha256 `7384429e33ee1f340fbffe46aa928a0099c163e1374a40f6f9f27468a6f16ddf`.
- Always run non-destructive `scripts/pico-flash.sh info` first when validating
  link/loader changes before triggering `scripts/pico-flash.sh flash`.

## Custom dongle firmware (hard rules)

Source `impl/g7pro-dongle/`, details `notes/25-custom-dongle.md`. Dongle = flash ID `856013`
(512 KB); controller = `CD7114`. Backup `binaries/g7pro-official/backups/dongle-v157-full-flash-20261223.bin`
holds this unit's VM/BTIF data: keep it private.

- Before any Pico work with the dongle: `scripts/pico-flash.sh clear` with nothing on the Pico's
  USB-A port, and confirm `state=EMPTY` (a pending store would auto-flash the controller image).
- Never `pico-flash.sh stage`/`flash` the dongle, never `impl/flash-vm/flash.sh write` on it.
- Never put the dongle in its bootloader on the Mac (CDC `boot`, report `0F 17 55 88`, `crash`
  three times): `dev-cycle` accepts any UBOOT device and could write the controller image to it.
- Write only slot B `[0x40000, 0x7D000)`; the dongle VM/BTIF sectors `0x7D000–0x7EFFF` and the boot
  chain are off limits.
- Reflash: `orb start; DG_NO_SEARCH=1 ./build.sh; orb stop`, then dongle into the Pico and
  `./dg.py write build/dongle-slot.bin` (keeps pairing; `dg.py restore` = stock slot B).

## Tooling

| tool | path / invocation |
|---|---|
| Ghidra 12.2 | `~/Applications/ghidra_12.2_PUBLIC` — GUI: `~/Applications/ghidra_12.2_PUBLIC/ghidraRun [project.gpr]` |
| Ghidra headless | `~/Applications/ghidra_12.2_PUBLIC/support/analyzeHeadless` |
| Ghidra scripts (22 Java + `run_bridge.py`) | `~/ghidra_scripts` |
| GhidraMCP bridge | `bridge-mcp-ghidra` (`~/.local/bin/bridge-mcp-ghidra`), HTTP server in Ghidra GUI on `127.0.0.1:8089` |
| kuna 1.1022 | `kuna` (`~/.local/bin/kuna`) |
| radare2 6.2.6 | `r2` / `radare2` (`/opt/homebrew/bin/r2`) |
| Python | `uv` (`uv run script.py` with PEP 723 inline deps, or `uv run --with pkg python ...`) |
| Rust | `cargo` / `rustc` (for final probes, hooks, trainers, mods, firmware) |
| Java | OpenJDK 25 (`/opt/homebrew/opt/openjdk@25`, linked as `/opt/homebrew/bin/java`) |

MCP `ghidra-mcp` is registered in OpenCode/T3 Code and Claude Code; in DeepSeek Harness it is
`mcp-ghidra` (serverName `ghidra`). With the Ghidra GUI open on a project, call
`connect_instance(project="<project>")` first — the bridge is lazy and only exposes 8 static
tools until attached.

## Process

1. **Identify the artifact.** File type, architecture, platform, build ID / hash, packing,
   sections, imports, strings. Record it. Use the right decompiler for the target (Ghidra for
   x86/ARM/MIPS/etc.; Kuna also handles JVM; `file`, `rabin2 -I`, `kuna functions` are fast first
   checks). AIs also read raw x86/ARM disassembly reasonably well.
2. **Write findings to Markdown as you go.** Every confirmed fact goes into `notes/*.md`:
   binary sha256, image base, address conventions (Ghidra VA vs file/vaddr offset vs runtime
   base+offset), functions, structs, constants, call paths, open questions. Notes are for you
   *and* for the agent: they survive compaction and handoff and stop the agent going in circles.
3. **Map the basic structure.** Entry point, `main`, key functions, branching, imported
   functions, string anchors, xrefs. Do this before diving deep.
4. **Get unstuck with hypothesis debugging** (mandatory when guessing starts):
   - form ONE specific, testable hypothesis;
   - append it to `HYPOTHESES.csv` (`hypothesis,test,conclusion,notes`) with the test that
     would definitively prove or disprove it;
   - run ONE surgical experiment (probe, logging, debugger, diff);
   - record `proved` / `disproved` / `need more info` in the same row;
   - repeat. Never test two hypotheses at once; never skip the CSV.
5. **Escalate when disassembly/decompilation stalls:**
   - debug the binary: set breakpoints on the interesting code and inspect live state;
   - logging/probes: enable existing logging or inject a probe (LD_PRELOAD interposer, hook,
     `/proc/<pid>/mem` read, emulator) that records to a file;
   - give the agent external access: computer use for desktop apps, or an API-controllable
     emulator for firmware;
   - change approach deliberately: e.g. follow strings in the binary instead of chasing xrefs
     (or the reverse); say explicitly what you are trying.
6. **Trust order:** shipped artifact (hash it) > measured memory/audio/call arguments >
   decompiled code > reference implementation > hypothesis. When decompile and measurement
   disagree, the measurement wins (decompiler prototypes are hints; live registers are the
   contract).
7. **Implementation:** prototype probes/helpers as single-file `uv` Python scripts (PEP 723
   inline dependencies) under `probes/`; implement real hacks (patches, hooks, trainers, mods,
   firmware, tools) in Rust (or C when targeting vendor SDKs/RP2040). Keep probes and their
   results next to the notes.
8. **Prior-art & tool/context hygiene (mandatory):**
   - **Check existing code first:** Before writing >100 lines of new tool, protocol, or driver
     code, check `notes/10-sdk-and-uboot-reference.md`, `third_party/` (`c2-open-firmware`,
     `FM-1-transporter`, `fw-AC63_BT_SDK`, `jl-uboot-tool`), and web search for existing
     implementations to adapt.
   - **Dedicated tools, never shell `cat`/`sed`/`grep`:** Always use `read`, `grep`, and `glob`
     for reading and searching files. Never run `sed -n`, `cat`, `grep -rn`, or `find` via
     `shell`, and never chain shell commands with `echo "===="` / `echo "---"` separators.
   - **Offload broad searches to `explore`:** When searching across large trees (`third_party/`,
     `toolchains/`, disassembly dumps), spawn the `explore` subagent so raw excerpts do not
     bloat main-thread context.
   - **Keep threads lean:** Persist confirmed facts to `notes/*.md` and `HYPOTHESES.csv` at each
     milestone and prefer starting a fresh thread once a major phase lands (before context
     exceeds ~150k tokens).

## Commands worth remembering

```sh
# quick triage
file <bin>; rabin2 -I <bin>; kuna functions <bin> | head
# fast pseudo-C for one address / whole binary
kuna decompile <bin> 0xADDR --addr
kuna decompile-project <bin> --stream --jobs auto -o <bin>.kuna
# radare2
r2 -q -c 'aaa; s main; pdf' <bin>        # -e bin.relocs.apply=true helps on some targets
r2 -q -c 'iS; ir; iz~password' <bin>

# Ghidra headless: import once, reuse the project
mkdir -p ghidra_projects/demo
GHIDRA_HEADLESS_MAXMEM=8G ~/Applications/ghidra_12.2_PUBLIC/support/analyzeHeadless \
  ghidra_projects/demo target -import <bin> -noanalysis \
  -scriptPath ~/ghidra_scripts -postScript ResearchDecompile.java 0xADDR
# later runs: replace "-import <bin>" with "-process <program name>"

# Ghidra GUI + MCP bridge
~/Applications/ghidra_12.2_PUBLIC/ghidraRun /path/to/project.gpr &
curl http://127.0.0.1:8089/check_connection
python3 ~/ghidra_scripts/run_bridge.py --project <project> [--program <name>] \
  ResearchDecompile.java 0xADDR
```

## Output conventions

- `notes/` — Markdown notes (start with `notes/00-overview.md`).
- `HYPOTHESES.csv` — hypothesis ledger (`hypothesis,test,conclusion,notes`), kept current.
- `notes/TODO.md` — open items (add new ones there; remove them when done).
- `probes/` — probe/helper scripts (`*.py` uv scripts, `*.rs`, C interposers).
- `binaries/` — read-only copies of the artifacts under analysis (never edited in place).
- `ghidra_projects/` — persistent Ghidra projects.
