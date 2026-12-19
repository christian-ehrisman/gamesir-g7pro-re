# Notes

Markdown notes for every confirmed finding. Start with `00-overview.md`.

Each note should record (when known):

- artifact sha256, file type, architecture, platform, build id
- image base and address convention (Ghidra VA = image base + ELF vaddr; runtime = base + offset)
- functions (address, name, purpose, arguments/return contract), structs, constants
- call paths and cross-references
- open questions and what would answer them

Update notes as you go — they survive context compaction and agent handoff, and keep the
agent from re-deriving or circling.
