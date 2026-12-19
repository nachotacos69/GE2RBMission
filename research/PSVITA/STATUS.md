# GE2RB Vita — session status / handoff

Updated: 2026-12-20 (during first continuation session after interruption)

## Resume here

1. Check Ghidra job and exports (one bounded command):

   ```bash
   tail -6 "$HOME/GE2RB_USA/logs/module-decompilation.status"
   ls -l "$HOME/GE2RB_USA/decompiled/"
   python3 -B tools/query_decompiled.py eboot --report
   ```

   `analyze_vita_modules.sh` is running serially: `eboot.bin.elf` first, then
   `god`, `god_menu`, `god_game`, `god_g998_Result`, `god_g999_Base`,
   `missionorder`, `god_g000_Field`. One Ghidra writer at a time. Do not start
   another until the status shows all DONE/FAILED. Logs are in
   `$HOME/GE2RB_USA/logs/`.

2. Query pseudocode with `tools/query_decompiled.py <module> ...` (bounded
   output; never cat the full `.c` export). Start with `.res` loader / language
   tables in `eboot`, then `god` / `god_menu` / `missionorder` / KST and mission
   module binding.

3. Record confirmed layouts and pseudocode citations in
   `research/PSVITA/README.md` (or a new topic file) and update this handoff.

## Verified and tested (see README.md)

- Active PCSE00789 patch chain: `system_update.res -> god_menu.res (sel 6
  patch.rdp @ 0x44c800) -> god_game.res (sel 6 patch.rdp @ 0x365800) ->
  god_g999_Base.res (sel 6 patch.rdp @ 0x1db800) -> default_db.res (sel 4
  package.rdp @ 0x22395000)`.
- Multi-language Pres header: `0x0c` = advertised locale count (3 in all
  observed resources), `0x1c` = stored directory tables (3 per-locale, or 1
  shared table with the 8-group table directly at `0x20` and no descriptors).
  Directory end `0x10`; 32-byte TOC entries; selectors C/D inline, 4/6 RDP
  stores; group-5 word units. Shared 1-table resources: `god_game_tree_rls.res`
  (game+menu), `god_g996_DlcError.res`, `god_m000_Boot.res`,
  `god_m002_Movie.res`, `god_m999_Error.res`. Loader semantics of `0x0c`/`0x1c`
  need decompiled confirmation.
- `blz4`: 32-byte header (`blz4`, i32 size, 8 zero, MD5), rotated 64 KiB zlib
  blocks; level 9/memLevel 8 reproduces stock `mission.kst` bytes exactly.
- `mission.kst`: 3 localized inline blz4 blobs in `default_db.res` group 2;
  stride 312, 955 sparse rows, max ID 31298, pool 302420. Localized strings at
  row pointers `0x124/0x128/0x12c/0x130/0x134`, `0x11c` appears to be an enemy
  icon ID array (needs decompiled confirmation).
- `mission_bgm.tr2`: 49 rows, 3 columns, localized names, parses with `Tr2`.
- Mission 562 module: 51 group-2 entries (including duplicate labels such as
  `state_meta_info.emi`, `event.dat`; `Res.find` requires unique labels so use
  direct entry iteration when duplicates are possible). Group 5 has 27 tables,
  group 6 three strings.
- KST <-> module binding: game group 0 has 747 entries (735 numeric mission
  prefixes, IDs 560..1312). KST has 955 rows; only 195 IDs directly intersect
  module prefixes. KST rows such as 10815, 20853, 31298 have no same-ID module,
  so a mission row must carry/indirect a module key (candidate row bytes around
  `0x08..0x17` and fields `0x14/0x16`; e.g. 20853 has u16 `0x16=345`, 31298 has
  790, 10815 has 307) — confirm via decompiled missionorder/eboot code. Do not
  guess the binding.
- Tests pass: `python3 -B tests/test_ge2rb_formats.py`.

## New tooling for input-limit safety

- `tools/query_decompiled.py`: bounded function/name/address/string/NID/code
  queries over `$HOME/GE2RB_USA/decompiled/`.
- Workflow rules added to `AGENT.md` (Provider request limit section): maintain
  this STATUS file, batch probes, cap outputs, use subagents for broad
  reconnaissance, and rotate sessions with a one-line resume prompt instead of
  ever reading old multi-MB session dumps.

## Open questions / next work

- `.res` loader: confirm `0x0c` (total language count? locale count?),
  `0x14/0x18` link fields, language selection logic, group-5 unit handling.
- KST reader/writer: confirm all 312-byte row fields and module reference,
  enemy icon list encoding, row sorting/bitmap regeneration.
- Mission module resource lookup: how EBOOT maps a KST mission row to a
  `god_game.res` module entry (735 modules vs 955 rows; direct ID prefix and
  possible alias/indirect field).
- TR2 schema expansion and mission editing writer plan after loaders confirmed.
- UI/editor implementation on VitaSDK after format writers are verified.
