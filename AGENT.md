# GOD EATER 2 RAGE BURST Vita Mission Editor (PCSE00789)

Build a standalone mission editor for **GOD EATER 2 RAGE BURST**, North American PS Vita release **PCSE00789, APP_VER 01.01**. This is a separate project from the PSP/PS Vita GOD EATER 2 editor. Keep findings, generated pseudocode, test inputs and version-specific layout knowledge separated by game and version. Reuse only the generic Vita UI foundation copied under `src/PSVITA/`; create new GE2RB research and tools here.

## Scope and paths

| Purpose | Location |
| --- | --- |
| Project code, tools, Ghidra scripts and research | `$HOME/GE2RBMission` |
| Intermediate builds and temporary test files | `$HOME/GE2RBMission/build/` (ignored) |
| Ghidra project directory and project name | `$HOME/GE2RB_USA/` and `GE2RB_USA` |
| Ghidra exports and logs | `$HOME/GE2RB_USA/decompiled/` and `$HOME/GE2RB_USA/logs/` |
| NID database for Ghidra | `$HOME/GE2RB_USA/resources/vita-nids-360` |
| FAGDec-decrypted ELF modules (read-only) | `/storage/emulated/0/GE2RB/PCSE00789_FAGDEC/` |
| Stock patch files (read-only) | `/storage/emulated/0/GE2RB/` (`patch.rdp`, `system_update.res`) |
| Decrypted installed game tree, base plus patch (read-only) | `/storage/emulated/0/Vita3K/ux0/app/PCSE00789/` |
| VitaSDK toolchain / package manager | `$HOME/vitasdk/` (`VITASDK`, installed with vdpm) |
| Vita3K+ Android log | `/storage/emulated/0/Vita3K/PCSE00789 - [GOD EATER 2 RAGE BURST].log` if present |
| Generic Vita UI source reused from GE2 | `src/PSVITA/` (`ui.*`, `keyboard.*`, `log.*`, `storage.*`) |
| Versioned research and format notes | `research/PSVITA/` |
| On-device editor data | `ux0:data/GE2RBMission/` |
| Vita rePatch deployment root when a target is confirmed | `ux0:rePatch/PCSE00789/` |

All game inputs are read-only. Never modify `/storage/emulated/0/GE2RB/`, `/storage/emulated/0/GE2RB/PCSE00789_FAGDEC/`, or `/storage/emulated/0/Vita3K/ux0/app/PCSE00789/`, and never alter hash sidecars. Keep generated decompiled C, Ghidra project databases, large exports and scratch files outside git under `$HOME/GE2RB_USA/` or `build/`.

## Current target

- Title: `PCSE00789` — **GOD EATER 2 RAGE BURST**, APP_VER `01.01`.
- Modules requested for decompilation first, in order: `eboot.bin.elf`, `god`, `god_menu`, `god_game`, `god_g998_Result`, `god_g999_Base`, `missionorder`, `god_g000_Field`.
- FAGDec ELF inputs are under `/storage/emulated/0/GE2RB/PCSE00789_FAGDEC/` (`eboot.bin.elf` at root and module ELFs under `bin/`).
- Compare with the decrypted installed tree under `/storage/emulated/0/Vita3K/ux0/app/PCSE00789/`: `system.res`, `system_update.res`, `patch.rdp`, `package.rdp`, `bin/*.self`, `sce_sys/param.sfo`. The stock patch folder has `patch.rdp` and `system_update.res`.
- There is no Japanese stock version supplied. The editor must handle the multi-language `.res` layout in this release. PCSE00789 stores three languages of the six-language format; mission editing must understand all stored language variants and pointers even when the user selects one display language.
- Mission field textures changed from GE2; `Trg_` button textures remain the same. RAGE BURST also associates enemy icons with enemies present in a mission; investigate and support them.
- `.tr2`, `.kst` and mission resources have improvements over GE2 Vita; derive their actual layouts, table schemas and runtime behavior from PCSE00789 rather than assuming the old editor formats are identical.

## Analysis and decompilation workflow

- Use Ghidra 12.2 with **VitaLoaderRedux** (installed extension under the Ghidra user config). Use `ArmElfPrxLoader` explicitly.
- Use a 512 MB Java heap: `GHIDRA_HEADLESS_MAXMEM=512M`, `GHIDRA_HEADLESS_JAVA_OPTIONS=-Djava.io.tmpdir=$HOME/GE2RB_USA/tmp -Xmx512m`. Run one headless writer at a time; do not parallelize Ghidra processes.
- Set `VLR_DATABASE_PATH=$HOME/GE2RB_USA/resources/vita-nids-360` and configure `NID Resolution.Database=Environment`, keeping `NID Resolution.Delete old names=false`. Resolve system NIDs with the versioned Vita database and resolve game-private imports/exports against exports from this exact PCSE00789 build. Preserve human names and distinguish functions from variables where evidence allows.
- Use the repository scripts under `ghidra_scripts/`: `PrepareVitaAnalysis.java` configures the environment database, and `ExportVitaAnalysis.java` writes bounded pseudocode, function coverage, NIDs, strings and analysis reports. Process the EBOOT first, then modules; keep a serial run log.
- Ghidra exports live in `$HOME/GE2RB_USA/decompiled/<module>.c`, `.functions.tsv`, `.nids.tsv`, `.strings.tsv`, `.analysis.txt`. Logs live in `$HOME/GE2RB_USA/logs/`. Never commit full generated pseudocode exports or project databases. Short research excerpts are allowed with the module, function name, virtual address and bounded reproduction query; distinguish verbatim excerpts from explanatory pseudocode.
- Account for ARMv7/Thumb-2, VFP/NEON, Thumb pointer bit 0 and interworking semantics. Never apply PSP MIPS/Allegrex assumptions or PSP addresses to Vita code. Recover NIDs as well as possible; record unresolved imports and analysis gaps instead of inventing names.

## Resource and format investigation rules

- Start with the `.res` loader and language tables in the decompiled EBOOT and `god`/`god_menu`/`missionorder` modules. The PCSE00789 `.res` format supports six language slots; determine how the three stored languages are selected, whether duplicate/shared payloads have distinct per-language pointers, and how repacking must rewrite all required language references atomically.
- Inspect files in bounded ranges using streaming readers; avoid copying whole RDP archives or extracting full resource trees. Check free space before large operations and clean temporary extracts after recording findings.
- Confirm the `Pres` envelope/header fields, group directory entries, selector tags, inline vs RDP extents, `blz4` compression and language-indexed naming from PCSE00789 code and data. The older GE2 Vita `blz2` layout is a reference only and must not be assumed identical.
- Establish `.kst` and `.tr2` header/row/column layouts from real PCSE00789 mission, article, quest, enemy and field resources. Keep readers read-only until round trips are verified on scratch copies.
- Probe missions through read-only readers. Verify that mission rows, language strings, module references, field IDs, enemy icon references and table relationships resolve on the supplied USA data before building writers.
- Keep game inputs immutable. All generated resource output must be staged outside the source trees with readback verification and failure rollback.

## Patching and platform rules

- PS Vita executable/module patching must use ARMv7/Thumb-2 instructions appropriate to the site's execution mode, including correct VFP/NEON and interworking behavior. There is no PSP/MIPS rule in this project.
- Audit every SCE relocation write before changing instructions. Reject patches that overlap loader-written words (even partially), and replay supported relocations at original and relocated segment bases in tests; correct on-disk branch bytes alone do not establish runtime correctness.
- Host scripts generate executable/module patches during build; do not embed executable patching in the runtime editor until a verified workflow exists. Verify exact input hashes, program headers and segment contents before shipping.
- Reuse only the generic Vita UI layer copied under `src/PSVITA/` (`ui.*`, `keyboard.*`, `log.*`, `storage.*`); build new GE2RB catalog, resource, compiler and mission code in this repository.
- VitaSDK is installed under `$HOME/vitasdk`; `VITASDK` is exported in `.bashrc`. Keep target ARMv7 binaries separate from host AArch64 compatibility tooling.
- Use native Termux tools and keep dependencies reproducible. Do not copy whole game archives into the workspace.

## Provider request limit (1000 input items)

The model provider rejects a request once its conversation `input` holds more than 1000 items; every user/assistant message part, tool call and tool result adds items, so a long session can fail even when individual outputs look small. Do not wait for that failure to recover manually.

- Keep a concise live handoff in `research/PSVITA/STATUS.md` (current milestone, verified findings, running jobs, next commands, open questions). Update it after each milestone so a fresh session can resume by reading only that file and an optional `git diff --stat`.
- Prefer fewer, batched tool calls: combine related shell probes into one script with a bounded summary instead of dozens of tiny calls. Never print a whole pseudocode export, resource tree, JSON dump or session log; query it with `tools/query_decompiled.py` or `grep`/Python filters and cap output lines explicitly.
- Use `tools/query_decompiled.py <module> --functions|--function|--search|--strings|--nids ...` for Ghidra exports; it enforces line/character budgets and truncation notices. Pass `--lines`/`--rows` only as large as needed.
- When a session becomes long or context feels bloated (roughly >100 tool calls or repeated large outputs), finish the current atomic step, write `research/PSVITA/STATUS.md`, and start a fresh session with: `continue GE2RBMission from research/PSVITA/STATUS.md`. Do not paste old transcripts back in.
- Do not use subagents or delegate work unless the user explicitly requests it. Work in the main session to reduce token usage and latency; keep reconnaissance bounded with targeted searches and concise findings with file/address citations.
- Never load a full session markdown file into context (older sessions can be tens of MB); use `grep -n '^## User'`, `tail -c`, or `tools/query_decompiled.py`-style bounded extraction instead.

## Input hygiene, logging and cleanup

- Keep every request, replay step list, generated table and dump bounded; prefer streaming/filtering over printing whole files.
- Temporary game extracts, screenshots, frame dumps, caches and probe logs must be deleted once the finding is recorded in research notes. Keep only evidence cited by research or required by a reproducible workflow.
- Write new findings with inputs, commands, observed bytes/pseudocode, expected behavior and open questions under `research/PSVITA/`. Update tools and tests alongside format discoveries.
- Do not commit full generated game pseudocode exports, Ghidra `.rep` databases, build caches or large binary fixtures. Keep source tools, tests, documentation and short cited research evidence in git.
- Use the configured GitHub account identity for commits. Commit only completed, coherent changes.
