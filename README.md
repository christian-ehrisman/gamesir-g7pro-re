# RE workspace

## Current target: GameSir G7 Pro + 2.4 GHz dongle

Controller/dongle firmware acquisition, unpacking, and custom-firmware
feasibility notes live in [`notes/00-overview.md`](notes/00-overview.md).
Mac-native build/test environment and flashing VM notes: `notes/06-macos-toolchain-and-env.md`; firmware skeleton in `impl/g7pro-fw/`; `scripts/setup-env.sh` + `scripts/env.sh` set up the toolchain/SDK.
Firmware images are not committed (proprietary vendor binaries); the scripts
that carve and decode them from a user-supplied GameSir Nexus install are in
`probes/` (`carve_nexus.py`, `ufw.py`, `jl_flash.py`, `hid_desc_scan.py`).
See `HYPOTHESES.csv` for the current evidence ledger.

---

Starter workspace for LLM-assisted reverse engineering, following
[LLM assisted reverse engineering](https://www.slowchronicle.com/posts/llm-assisted-reverse-engineering).

## Layout

```
AGENTS.md          agent instructions / workflow (read this first)
HYPOTHESES.csv     hypothesis ledger for hypothesis-debugging
notes/             Markdown findings (start with 00-overview.md)
probes/            uv Python probes, Rust probes, C interposers
binaries/          read-only copies of the artifacts being analysed
ghidra_projects/   persistent Ghidra projects
```

## Installed environment

| component | version | location |
|---|---|---|
| Ghidra | 12.2 (+ macOS arm64 native build) | `~/Applications/ghidra_12.2_PUBLIC` |
| GhidraMCP extension | 7.2.0 (Ghidra 12.2 build) | `~/Library/ghidra/ghidra_12.2_PUBLIC/Extensions/GhidraMCP` |
| GhidraMCP bridge | 7.2.0 (`bridge-mcp-ghidra`) | `~/.local/bin/bridge-mcp-ghidra` |
| Ghidra research scripts | 22 Java + `run_bridge.py` | `~/ghidra_scripts` |
| kuna | 1.1022 | `~/.local/bin/kuna` |
| radare2 | 6.2.6 | `/opt/homebrew/bin/r2` |
| Java | OpenJDK 25.0.5.1 | `/opt/homebrew/opt/openjdk@25` (linked) |
| Python | 3.x + uv | `uv` on PATH |
| Rust | 1.82 | `~/.cargo/bin/cargo` |

Skills (installed in `~/.agents/skills`, `~/.claude/skills` and `~/.config/opencode/skills`):
`ghidra-decompile`, `kuna-decompiler`, `hypothesis-debugging`, `grill-me`, `grilling`.

## Daily use

1. Put the artifact in `binaries/` (keep it read-only) and hash it: `shasum -a 256 <bin>`.
2. Start the agent in this folder and point it at the binary:
   > Analyse `binaries/<name>`. Identify type/platform/build, document findings in `notes/`,
   > then map its basic structure (main functions, branches, imports). Use the ghidra-decompile
   > and kuna-decompiler skills; use hypothesis-debugging when stuck.
3. For interactive Ghidra + MCP work: `~/Applications/ghidra_12.2_PUBLIC/ghidraRun` (open your
   project), check `curl http://127.0.0.1:8089/check_connection`, then use the `ghidra-mcp` tools
   (call `connect_instance(project="<name>")` first).
4. Before starting when the goal is fuzzy:
   > Use skill /grill-me to ask me up to 5 questions whose answers are crucial for your further
   > progress. Ask only one question at a time.
   (In harnesses without slash skills, say "use the grilling skill".)

See `AGENTS.md` for the full workflow, command cheat-sheet and output conventions.
