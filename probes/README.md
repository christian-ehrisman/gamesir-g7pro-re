# Probes

Definitive experiments that prove or disprove hypotheses in `../HYPOTHESES.csv`.

- Python: single-file scripts with inline dependencies, run with `uv run probe.py`
  (PEP 723 header: `# /// script` / `# dependencies = [...]` / `# ///`).
- Rust: for real hacks and tools (hooks, trainers, mods, firmware) — or `rustc probe.rs`.
- C: interposers/injectors (e.g. `LD_PRELOAD` / `DYLD_INSERT_LIBRARIES` loggers).

Name probes after the hypothesis they test. Record results in the CSV and in `../notes/`.
