# GOD EATER 2 RAGE BURST (PCSE00789 01.01) — verified format notes

Updated 2026-12-29. See [current handoff](STATUS.md),
[executable/menu evidence](PATCHES.md) and [release history](../../changelog.md).
Offsets are **bytes** unless explicitly described as typed-pointer indices.
Stock measurements are observations of the supplied dump; host structural
validation is not proof of gameplay correctness for arbitrary edits.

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
pseudocode/databases stay outside git. Short cited excerpts are included here;
`FUN_*` names are generated and `god_*`/`main_*` names can be NID-derived.
Do not present them as recovered original source symbols.

### Evidence convention

Record **module → function → virtual address → bounded query → excerpt →
interpretation/uncertainty**. Label simplified examples as explanatory
pseudocode, not verbatim output. Addresses remain usable when export line
numbers change. Local exports are `$HOME/GE2RB_USA/decompiled/`.

```bash
python3 -B tools/query_decompiled.py god --function god_D01741C9 --lines 220
python3 -B tools/query_decompiled.py eboot --xrefs survivalDBSetupMission --rows 8
```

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
patch span resolve in that master (EBOOT `FUN_810189b4` at `0x810189b4` and
`FUN_81017f88` at `0x81017f88`, assert name `resMasterRdpPath`,
and handled by `vita_res.Res`).
The `patch.rdp` file is 5,070,848 bytes in this dump and matches the supplied
`/storage/emulated/0/GE2RB/patch.rdp`.

## New multi-language `.res` layout

Compared with the earlier GE2 Vita format (PCSG00240), PCSE00789 stores language
directory tables inside each Pres envelope. Observed header (32 bytes):

| Offset | Observed field |
| --- | --- |
| `0x00` | `Pres` magic |
| `0x04` | Zero/reserved here; earlier GE2 had `0x20` |
| `0x08` | Marker, e.g. `08 03 e2 23 ...` |
| `0x0c` | Advertised locale count: 3 here |
| `0x10` | Directory end / payload start: `0x1bbb0` in the stock update root |
| `0x14` | Master selector and 2048-byte block offset; zero in this root |
| `0x18` | Master span; zero in this root |
| `0x1c` | Stored directory count: 1 or 3 observed; reader supports up to 6 |
| `0x20 + i*8` | `(table_offset, table_size)` only when stored count > 1 |

For `0x1c > 1`, the header is aligned after the descriptors (`0x40` for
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
three locale tables carries its own inline blz4 blob and payload. Runtime
field-copy evidence is `god_D01741C9` at **0x81017532** (source/assert
interpretation: `godDB_copyMissionFromDB`). Module binding uses `+0xe0`
through the module table, not a calculation from a filename prefix.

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

| Row offset | Current interpretation |
| --- | --- |
| `0x0e0` | u16 module-table index |
| `0x0e2` | u16 Mission Order sort key, not clear flag |
| `0x0ec`, `0x0ee` | u16 Link Support Device article IDs |
| `0x0f0` | Rank/category byte |
| `0x0f4` | Semantics not established here; preserve |
| `0x0f8` | Expected-Aragami card count |
| `0x0f9..0x0fd` | Up to five card frame bytes |
| `0x102..0x10f` | Seven u16 survival continuation IDs |
| `0x110` | u16 continuation count |
| `0x112` | Byte continuation flag |
| `0x118` | Variable field not established here; preserve |
| `0x11c` | Pointer to length-prefixed 2-byte support-NPC pairs `(class_id, flag)` |
| `0x120` | Variable field not established here; preserve |
| `0x124` | Title string pointer |
| `0x128` | Briefing string pointer |
| `0x12c` | Field/location display string pointer |
| `0x130` | Objective/time/difficulty string pointer |
| `0x134` | Context string pointer |

Stock solo mission `20842` has zero support-NPC pairs; the standard populated
roster has 45 `(1,0)..(45,0)` pairs. EBOOT `FUN_81044d5a` at **0x81044d5a**
scans runtime pairs for flag-1 mandatory members, stopping at three. This is
**not** the expected-enemy-card list. The writer has host output regressions.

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
KST IDs reuse/alias modules and some module entries are DLC/extra records).
The binding field is recovered: use the table path below, not filename or
mission-ID arithmetic.

## Read-only verification

`python3 -B tests/test_ge2rb_formats.py` passes: 3-language RES tables, active
patch chain, blz4 exact roundtrip/MD5, 955-row 312-byte KST localization, and
49-row localized `mission_bgm.tr2`, plus a mission-562 module resource check.

## Confirmed module binding and current clone identifiers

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
  inside an unchanged-field donor (`NPC.fpth`, `npc_ai_seq.nas`, `col.ml`,
  `geometry_volume.gmvl`, `.stbl` etc.) are preserved; field changes deliberately
  import destination assets and adapt enemy routes.
- The availability filter ignores 10000..19999, but that does not define the
  free/story classifier. Current clones use unused **20000..29999** IDs,
  normally starting **21313**. Old 30000+ drafts migrate with chain references.
  Clone rows use parser type 2, category 7 (bucket 6), variant
  4, prerequisite slots `+0x0c..+0x15` zeroed, `+0x08=1`, `+0x0a=0`.
- The unreleased `missionorder.self` edits at `0x8101e4d2`/`0x8101e4dc` handle
  count zero without touching loader relocation targets. The interim wide hook
  overlapped a MOVW relocation at `0x8101e4ce` and is not deployable. The entire
  positive-count path, including allocation/null checks, remains stock.
  Earlier broad bypasses are removed. Separately, the 00.26 candidate's
  `tools/missionorder_menu.{S,ld,py}` adds a virtual seventh UI entry mapped to
  that bucket, excludes it from Extras and leaves stock labels intact. It does
  not extend KST type 0..5 or the parser allocation. Details, hook addresses,
  memory-layout guards and instruction tests: [PATCHES.md](PATCHES.md).
  `tools/build_ge2rb_patches.py`
  wraps the patched ELF with the FAGDec `self_auth.bin` authority
  `0x210000101cca0315` as FSELF and stages `missionorder.self` +
  `self_auth.bin` under
  `/storage/emulated/0/GEB_TOOLS/GE2RBMission/patches/PCSE00789/01.01/`.
- EBOOT `FUN_8104478e` at `0x8104478e` (`getSurvivalDBMissionCntx`) reads
  chains at `+0x102`, count at `+0x110`, byte flag at `+0x112`.
  **Seven** IDs fit before the count; the accessor's asserted ceiling of 16
  does not prove 16 safe inline slots. Clones clear inherited chains; the UI
  links root plus up to seven continuations. No EBOOT patch is required.
- A linked **custom** continuation keeps type 2 / variant 4 but uses hidden
  category **249** (`256 - 7`), flag 1 and count 0. Rebuild cleanup must recognize
  it in both KST and DLC identities, not just the root's category 7. The shared
  `rb_kst_row_is_custom_clone()` does this without removing stock category-249
  phases, which are type **3** in all three locale tables. This fixes the
  supplied 21315 -> 21316 chain's duplicate-ID failure when rebuilding from
  already-generated resources; see [current reproduction](STATUS.md).
- Host validation: `tests/host_rb_test.c` + `tests/host_validate.py` verify
  independent donor/clone modules, clone-only HP/display/quest overrides,
  byte-identical stock labels in 3 locales, and preserved field assets.
  They also cover repeated cloned Survival KST builds, all seven continuations,
  unlink/deletion and genuine ID collisions. `tests/test_host_backend.py
  --project /path/to/project.bin` additionally rebuilds from its own scratch
  output and compares localized KST/DLC bytes and module bindings.

## Mission Order types and sample validation

- Mission Order `Type` is KST row byte `+4`: 0 Standard Mission, 1 Hard
  Mission, 2 Extras, 3 Special, 4 GE2RB Missions, 5 Special Missions.
  `Category` is KST row `+0xf0` (1..15): Standard/Hard/Special/Special
  Missions use difficulty labels `source_code_text` 1070..1084; Extras uses
  special rank names 1090..1104; GE2RB Missions uses 1110..1114. Clone rows
  are type 2 / category 7; virtual UI entry 6 presents them as Custom Missions.
  Row 1096 remains the stock unused "Category 6" placeholder.
- Scanned all 735 stock mission modules / 10,290 TR2 tables: all parse, max
  columns 73 (`en_base`), max rows 463 (`virtual_motion`). `en_base` rows max
  9, so the 12-row editor cap covers every stock mission. Sample missions
  across all 6 types (560, 562, 20853, 20857, 20821, 21147, 21235, 21249,
  31276) are covered by read-only tests.
- `god_g998_Result.res` carries an identical 3-locale `mission.kst` copy used
  by result/reward lookup. The writer synchronizes Base/Result and other
  preloaded copies (Title, Demo, viewer) through selector-6 patch blocks.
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
  `god_D01741C9` at **0x81017532** copies both through `short *` arguments:

  ```c
  /* Verbatim assignments; both arrays have short elements. */
  param_2[0x779] = param_3[0x76];
  param_2[0x7ab] = param_3[0x77];
  ```

  Input byte offsets `+0xec/+0xee` therefore map to runtime byte offsets
  **`+0xef2/+0xf56`**, not `+0x779/+0x7ab`. Reproduce with the bounded
  `god_D01741C9` query above and inspect its signature before interpreting
  indices as bytes. This is evidence for two device slots, not enemy icons;
  module `god`, `god_EB8A2749` at **0x81025168**, resolves them to article effects
  (query: `python3 -B tools/query_decompiled.py god --function god_EB8A2749 --lines 100`).
- `god_menu.res` group 4 `article_nodbg.kst` (localized, stride 72, 5240 rows,
  max ID 10248) stores type-21 device rows: name pointer at `+0x1c`, seven
  signed attack values at `+0x20..+0x2d`, three `lsd.tr2` row IDs at
  `+0x3e/+0x40/+0x42`.
- `god_g998_Result.res` and `god_g999_Base.res` group 2 `lsd.tr2` share the
  same 202-row nine-column table. Result group 2 also has localized
  `data-GameData-game-db-lsd-Tr2-lsd_str.tr2` descriptions keyed by device
  article ID. Result/Base entries inside patched envelopes can use inline
  selectors that resolve through the Pres master link.


## Reward/card fields, field assets and large-file offsets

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

## Reproduce validation

```bash
python3 -B tests/test_ge2rb_formats.py
python3 -B tests/test_project_format.py
python3 -B tests/test_editor_regressions.py
python3 -B tests/test_executable_patches.py
python3 -B tests/test_host_backend.py
```

The backend runner builds real local game resources and checks KST/TR2 output,
class/spawn remaps, field assets, custom devices, party mode and entry points.
Focused helpers test save/publication failure paths. None of these tests runs
the game's UI or proves the unfinished top-level-menu replacement works.
