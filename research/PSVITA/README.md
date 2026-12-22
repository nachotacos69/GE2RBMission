# GOD EATER 2 RAGE BURST (PCSE00789 01.01) — initial workspace findings

Target supplied for this project is the North American PS Vita release
**PCSE00789, APP_VER 01.01** (`GOD EATER 2 RAGE BURST`). Inputs are read-only:

- FAGDec-converted ELF modules: `/storage/emulated/0/GE2RB/PCSE00789_FAGDEC/`
  (`eboot.bin.elf` and `bin/*.self.elf`)
- active patch pair: `/storage/emulated/0/GE2RB/{patch.rdp,system_update.res}`
- decrypted installed base + patch tree:
  `/storage/emulated/0/Vita3K/ux0/app/PCSE00789/` (`package.rdp`, `bin/`,
  `sce_sys/param.sfo`, `system.res`, `system_update.res`, and DLC `data_0..f`)

## Ghidra decompilation

Ghidra 12.2 + VitaLoaderRedux with the Vita 3.60 NID database is configured in
`$HOME/GE2RB_USA/` (`GE2RB_USA.gpr`, `decompiled/`, `logs/`,
`resources/vita-nids-360/`). `tools/analyze_vita_modules.sh` imports the
requested modules serially with `ArmElfPrxLoader` and exports pseudocode,
functions, NIDs, strings and analysis reports into that workspace. Generated
pseudocode/databases stay outside git.

## Active resource chain

`system_update.res` is the live root RES. In PCSE00789 it redirects the
`god_menu.res` root entry (all three language tables) to selector `6`
(`patch.rdp` at byte `0x44c800`). The live chain is:

```text
system_update.res (root, 3 language tables)
  -> god_menu.res    [sel 6 patch.rdp @ 0x44c800]
    -> god_game.res  [sel 6 patch.rdp @ 0x365800]
      -> god_g999_Base.res [sel 6 patch.rdp @ 0x1db800]
        -> default_db.res  [sel 4 package.rdp @ 0x22395000]
```

The base `system.res` and `package.rdp` copy of `god_menu.res` are separate
from the active patched hierarchy; readers/tests should use `system_update.res`.
Selector observed mapping: `4 = package.rdp`, `6 = patch.rdp`, `C/D = inline in
the selected RES envelope (or its linked master)`, `0 = null`. Selector `3` is
loose-file records. Patch envelopes store directory tables and carry master
links at header `0x14` (selector + 2048-byte block offset) and `0x18` (master
span) to the full base envelope in `package.rdp`; inline payloads beyond the
patch span resolve in that master (confirmed in `FUN_810189b4`, `FUN_81017f88`
and handled by `vita_res.Res`).
The `patch.rdp` file is 5,070,848 bytes in this dump and matches the supplied
`/storage/emulated/0/GE2RB/patch.rdp`.

## New multi-language `.res` layout

Compared with the earlier GE2 Vita format (PCSG00240), PCSE00789 stores language
directory tables inside each Pres envelope. Observed header (32 bytes):

- `0x00`: `Pres`
- `0x04`: zero/reserved in this release (earlier GE2 had `0x20`)
- `0x08`: marker bytes, same `08 03` prefix (e.g. `08 03 e2 23 ...`)
- `0x0c`: total locale count advertised by the envelope (3 in PCSE00789)
- `0x10`: end of all directory tables / start of payload (`0x1bbb0` in
  `system_update.res`)
- `0x14`, `0x18`: link/body fields (zero here)
- `0x1c`: stored directory table count (1 or 3 observed in this release;
  format allows up to 6)
- `0x20 + i*8`: `(table_offset, table_size)` for stored table `i` when
  `0x1c > 1`; the header size is aligned after these descriptors (`0x40` for
  3 tables). When `0x1c == 1` there is **one shared directory table for all
  locales** and the 8-group table starts directly at `0x20` with no
  descriptor array: `god_game_tree_rls.res` has `data_start = 0xa0`, group 1
  directory at `0x60` with count 1, one 32-byte TOC entry and names
  `tree.self`; `god_m000_Boot.res`, `god_m002_Movie.res`,
  `god_m999_Error.res`, `god_g996_DlcError.res` and the menu copy of
  `god_game_tree_rls.res` use the same form. The loader's exact meaning of
  `0x0c`/`0x1c` still needs decompiled confirmation.

Each locale block starts with an 8-group table of `(directory_offset, count)`
absolute offsets into the RES envelope, followed by 32-byte TOC entries and
name arrays, equivalent to the old Pres group directory. Inline selectors
`C/D` are offsets relative to the RES envelope base; group-5 entries count
32-bit words (`units * 4`). External selectors point into the RDP stores.

Only three language directory tables exist in PCSE00789, storing English,
French and Spanish text (verified from localized KST/TR2 strings). Many
external resource entries point to the same RDP extent across all three
language tables, while localized inline resources have distinct inline
offsets and data in each language table. Any writer must reproduce or update
every locale directory/pointer required by the game's locale selection.

## blz4 compression

PCSE00789 resource blobs use `blz4` instead of GE2's `blz2`:

- header (32 bytes): `blz4`, `i32 expanded_size`, 8 reserved zero bytes, MD5
  of expanded data
- repeated `u16 compressed_chunk_size` + zlib-wrapped deflate chunk
- chunks are split 64 KiB from the logical start with the first chunk being the
  remainder; stored order is `[last, first, middle...]` and decoded in order
  `[1..N-1, 0]`

Implemented in `tools/blz4.py` using Python `zlib`. Re-encoding all three
stock `mission.kst` language blobs reproduces the original compressed bytes
byte-for-byte (zlib level 9, memLevel 8).

## Mission KST (PCSE00789)

The active `mission.kst` is group 2 slot 0 of `default_db.res`; each of the
three locale tables carries its own inline blz4 blob and payload. (Updated
field layout from decompiled `godDB_copyMissionFromDB` and eboot `src/lib/kst.c`
is recorded in `STATUS.md`; KST module binding is `mission_id % 10000`.)

| locale | inline location | stored | expanded | SHA-256 prefix |
| --- | --- | ---: | ---: | --- |
| 0 (English) | `0xc0000e50` | 154,425 | 524,045 | `21d5455df6832eb1` |
| 1 (French) | `0xc0026f00` | 167,357 | 578,484 | `1a1afe34a1b7033f` |
| 2 (Spanish) | `0xc0050250` | 158,734 | 546,856 | `4c1d365dc0a91e10` |

KST header remains `kst1` + `(stride=312, count=955, bitmap_index=24,
rows_offset=4460)`, with 123 bitmap pages and maximum ID 31298 (sparse IDs
560..31298). The old 164-byte GE2 row is replaced by a 312-byte row. Rows for
the same mission ID share structural bytes up to offset `0x124`; localized
variable pointers differ per locale. Observed string pointers (locale 0
example):

- `0x11c`: u16-counted array of 2-byte support-NPC pairs `(class_id, flag)`.
  Stock solo missions (for example `20842`) have count 0; populated rows
  enable the support-NPC / 4-player party path (standard stock roster is 45
  `(1,0)..(45,0)` pairs). EBOOT `FUN_81044d5a` scans the array for flag-1
  mandatory members up to three. `+0x124`: title string
- `0x128`: description/briefing string
- `0x12c`: field/location display string
- `0x130`: objective/time/difficulty string
- `0x134`: extra context string (empty for most missions)
- `0x0f0`/`0x0f4`/`0x0f8`, `0x118`, `0x120`: other variable fields with
  per-mission structure; exact semantics pending decompiler confirmation.

All 955 rows are readable in all three languages with
`tools/ge2rb_kst.py` + `tools/inspect_ge2rb_missions.py`.

## TR2 observations

`mission_bgm.tr2` in `default_db.res` retains the `.tr2` magic/column header
format and parses with the new reader (`tools/ge2rb_tr2.py`). PCSE00789 has
49 BGM set rows (up from 41), localized per locale (names differ; IDs/schema
same), with columns `mission_bgm_name`, `mission_bgm_anagura_progress`,
`mission_bgm_resource_id`. Mission modules contain new/enlarged tables such
as localized `en_base` (71 columns, expanded 14,336 bytes for mission 562),
`en_group.tr2`, and per-language inline copies of `en_base` /
`en_trig_group` and group-5 tables; external model/field assets remain shared.

## Mission module enumeration

Active `god_game.res` group 0 has 747 entries, of which 735 start with a numeric
mission prefix. KST IDs are not the same set as module filename prefixes (many
KST IDs reuse/alias modules and some module entries are DLC/extra records); the
new row's module reference field must be recovered from decompiled code before
binding rows to module archives.

## Read-only verification

`python3 -B tests/test_ge2rb_formats.py` passes: 3-language RES tables, active
patch chain, blz4 exact roundtrip/MD5, 955-row 312-byte KST localization, and
49-row localized `mission_bgm.tr2`, plus a mission-562 module resource check.

## Confirmed mission module binding and custom clone identifiers (build 00.03)

- Mission module resolution is `mission.kst` row `+0xe0` (u16 module index)
  -> `god_game.res` group-5 `MissionModuleID_tbl` word -> group-0 module
  slot. Verified for all 955 stock rows against `mission_id % 10000` module
  prefixes. `tools/ge2rb_game.py:mission_module` now uses this path.
- Module archive names and localized TR2 labels follow
  `[ID]_[FIELD]_[RankType][index]` (e.g. `562_Park_NormalRank01` owning
  `data-GameData-mission-562_Park_NormalRank01-db-enemy-Tr2-en_base.tr2`).
  Clones now receive isolated copies named `<ID>_<FIELD>_Custom<NN>` in
  generation order, rewrites of all embedded TR2 labels, a reused unused
  group-0 module slot (13 stock `TrialMission` slots exist), and an appended
  `MissionModuleID_tbl` entry pointed to by clone row `+0xe0`. Field assets
  inside the donor envelope (`NPC.fpth`, `npc_ai_seq.nas`, `col.ml`,
  `geometry_volume.gmvl`, `.stbl` etc.) are preserved byte-for-byte.
- Mission Order ignores IDs 10000..19999; clones now use free IDs
  30000..31298 and old `10xxx` drafts migrate on load. Clone rows use type 2
  (Extras), category 7 (bucket 6, `source_code_text.tr2` row 1096 patched
  from `Category 6` to UTF-16LE `Custom Missions` in all 3 locales), variant
  4, prerequisite slots `+0x0c..+0x15` zeroed, `+0x08=1`, `+0x0a=0`.
- `missionorder.self` has three guarded Thumb-2 branch patches in
  `update_mission_array_task` (VAs `0x8101e4cc`, `0x8101e54c`, `0x8101e632`)
  so empty category buckets do not assert. `tools/build_ge2rb_patches.py`
  wraps the patched ELF with the FAGDec `self_auth.bin` authority
  `0x210000101cca0315` as FSELF and stages `missionorder.self` +
  `self_auth.bin` under
  `/storage/emulated/0/GEB_TOOLS/GE2RBMission/patches/PCSE00789/01.01/`.
- EBOOT Survival code (`FUN_8104478e`, `FUN_81044ffe`, `main_DDD7EB39`) reads
  continuation chains from KST row `+0x102` (up to 16 u16 IDs), `+0x110`
  count and `+0x112` flag. No EBOOT patch is required for PCSE00789 custom
  rows; all chain data is in mission.kst.
- Host validation: `tests/host_rb_test.c` + `tests/host_validate.py` verify
  independent donor/clone modules, clone-only HP/display/quest overrides,
  Custom Missions labels in 3 locales, and preserved field assets.

## Mission Order types and sample validation (build 00.04)

- Mission Order `Type` is KST row byte `+4`: 0 Standard Mission, 1 Hard
  Mission, 2 Extras, 3 Special, 4 GE2RB Missions, 5 Special Missions.
  `Category` is KST row `+0xf0` (1..15): Standard/Hard/Special/Special
  Missions use difficulty labels `source_code_text` 1070..1084; Extras uses
  special rank names 1090..1104; GE2RB Missions uses 1110..1114. Clone rows
  are type 2 / category 7 ("Category 6" placeholder row 1096 patched to
  Custom Missions).
- Scanned all 735 stock mission modules / 10,290 TR2 tables: all parse, max
  columns 73 (`en_base`), max rows 463 (`virtual_motion`). `en_base` rows max
  9, so the 12-row editor cap covers every stock mission. Sample missions
  across all 6 types (560, 562, 20853, 20857, 20821, 21147, 21235, 21249,
  31276) are covered by read-only tests.
- `god_g998_Result.res` carries an identical 3-locale `mission.kst` copy used
  by result/reward lookup. Build 00.04 updates both `default_db.res` and
  `god_g998_Result.res` copies and relinks the Result module into god_game.
- Crash dump audit (build 00.03): 207 KiB `RbEncounter`, 49 KiB `RbEnemies`
  and 64 KiB `copy_stream` buffer were stack-allocated on Vita's main stack,
  causing psp2core dumps on Enemies/Spawns/Build. They are now heap-allocated
  (or dynamically sized), `RbTr2` column type storage was shrunk to 16 bytes,
  and `sceUserMainThreadStackSize` is set to 1 MiB. UI fixes: Triangle now
  clones, Select/Start builds, clone drafts load the donor module in enemy/
  spawn screens, and rank labels/filter no longer have an off-by-one error.

## Mission Link Support Device resources (PCSE00789)

- `mission.kst` row `+0xec` and `+0xee` contain two u16 device article IDs
  (`+0xee` is only populated on a few missions). `god` module
  `god_D01741C9` copies both into runtime fields `+0x779` and `+0x7ab`, and
  Result `god_EB8A2749` resolves them to article effects.
- `god_menu.res` group 4 `article_nodbg.kst` (localized, stride 72, 5240 rows,
  max ID 10248) stores type-21 device rows: name pointer at `+0x1c`, seven
  signed attack values at `+0x20..+0x2d`, three `lsd.tr2` row IDs at
  `+0x3e/+0x40/+0x42`.
- `god_g998_Result.res` and `god_g999_Base.res` group 2 `lsd.tr2` share the
  same 202-row nine-column table. Result group 2 also has localized
  `data-GameData-game-db-lsd-Tr2-lsd_str.tr2` descriptions keyed by device
  article ID. Result/Base entries inside patched envelopes can use inline
  selectors that resolve through the Pres master link.


## Reward/icon KST fields, field assets and large-file offsets (build 00.07)

- `mission.kst` row `+0x1c..+0x5b` = 32 u16 reward article IDs,
  `+0x5c..+0x7b` = 32 u8 weights, `+0x7c..+0x9b` = 32 u8 quantities,
  `+0x9c..+0xbb` = 32 u8 extra bytes, and `+0xe8` = count of non-zero reward
  IDs (matching the observed stock rows). The real expected-enemy card list is
  `+0xf8` (count 1..5) and `+0xf9` (AvatarCard_Aragami frames 0..96); the
  editor exposes both fields. `+0x11c` is instead the support-NPC roster used
  for solo vs 4-player/NPC missions.
- Field-specific module group-2 entries for a field change: `col.ml`,
  `NPC.fpth`, `geometry_volume.gmvl`, `Field_*.ixo`, `npc_hub.tr2`,
  `dig.tr2`; copying them from a stock module of the target field and
  updating group-5 `FieldID_tbl` plus adapting `MS_*.res` route/patrol
  tables produces a valid module for the new field.
- PCSE00789 `package.rdp` is 2.6 GiB and several resource offsets
  (`article_nodbg.kst`, `default_dlc.res`) exceed signed 32-bit `off_t`.
  Vita newlib stdio seeks truncate; runtime reads must use `sceIoOpen` +
  `sceIoLseek` (64-bit `SceOff`). Host builds use 64-bit `off_t`.
- nus3bank ATRAC loop points are exposed in the RIFF `smpl` chunk
  (24-byte loop record: cue/type/start/end/fraction/play count). Tracks with
  `end > start` are looped; `resources.vdb` format 02 appends
  `loop_start`/`loop_end` (u32 each) to each 224-byte BGM record.
