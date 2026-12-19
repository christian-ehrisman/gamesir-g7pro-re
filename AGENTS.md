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
| `g7pro-build-chain` | Use for **any** GameSir G7 Pro / JieLi AC695X BR23 firmware work here: host tests, pi32v2 cross-build, pi32d/pi32emu/pi32fw, stock image analysis, BR23 UBOOT dump/flash via the Alpine VM or `cpc` |

Prompt for grilling: *"Use skill /grill-me to ask me up to 5 questions whose answers are crucial for your further progress. Ask only one question at a time."*
(If `/grill-me` is not exposed as a slash command, say "use the grilling skill".)

## G7 Pro build chain (project-specific)

- Read/use skill `g7pro-build-chain` (`.opencode/skills/g7pro-build-chain/SKILL.md`)
  for all firmware build/test/disassembly/flashing work.
- Setup: `scripts/setup-env.sh` (idempotent), then `source scripts/env.sh`.
- Stable entrypoint: **`scripts/g7.sh`** — `status`, `test`, `build`, `disasm`,
  `emu`, `vm-build`, `vm-run`, `vm-dump`, `vm-write`, `vm-reset`.
- Host tests: `cd impl/g7pro-fw && make test` (also `scripts/g7.sh test`);
  cross-build: `scripts/g7.sh build`.
- UBOOT mode: hold **Xbox/Logo + Menu** while plugging USB-C -> USB
  `4c4a:2342` "BR23 UBOOT1.00". Full backup at
  `binaries/g7pro-official/backups/controller-v255-full-flash.bin` (sha256
  `e158b1b4f264257bd62555f9d53393661d88e289457e773868d870e3f640bc16`).
- Never write flash without verifying that backup; never cross-flash controller
  and dongle firmware; preserve boot chain/VM/BTIF/calibration.
- For Windows `cpc` work in T3 Code use the `cpc` environment via
  `delegate_task` (`target.environmentId` `9fcc5c08-780f-4a6e-8daf-289bc1d5a7d8`);
  `jl-uboot-tool` is staged at `C:\Users\chris\AppData\Local\Temp\jl-uboot-tool\`.
- Details: `notes/06-macos-toolchain-and-env.md`, `impl/flash-vm/README.md`.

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
   firmware, tools) in Rust. Keep probes and their results next to the notes.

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
- `probes/` — probe/helper scripts (`*.py` uv scripts, `*.rs`, C interposers).
- `binaries/` — read-only copies of the artifacts under analysis (never edited in place).
- `ghidra_projects/` — persistent Ghidra projects.
