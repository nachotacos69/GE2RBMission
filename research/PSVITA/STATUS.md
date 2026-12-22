# GE2RB Vita — session status / handoff

Updated: 2026-12-21 (build 00.16 continuation session)

## Resume here

1. Check Ghidra job and exports (one bounded command):

   ```bash
   tail -6 "$HOME/GE2RB_USA/logs/module-decompilation.status"
   ls -l "$HOME/GE2RB_USA/decompiled/"
   python3 -B tools/query_decompiled.py eboot --report
   ```

   Completed exports (all exit=0; pseudocode/logs in `$HOME/GE2RB_USA/`):
   `eboot.bin.elf` (15,569 funcs, 17.4 MB C), `god` (3,110, 1
   decompile failure), `god_menu` (66), `god_game` (94), `god_g998_Result`
   (1,225), `god_g999_Base` (5,314, 3 failures), `missionorder` (766),
   `god_g000_Field` (4,115, 2 failures). All 8 requested modules are done.
   `resolved_nids=0` in reports because game-private exports keep `main_*` /
   `god_*` NID names; source function names are recoverable from embedded
   assert literals (e.g. `src/lib/kst.c`, `godDB_copyMissionFromDB`) and
   `--xrefs` maps string references to function addresses. One Ghidra writer
   at a time; logs are in `$HOME/GE2RB_USA/logs/`.

2. Query pseudocode with `tools/query_decompiled.py <module> ...` (bounded
   output; never cat the full `.c` export). Useful modes: `--report`,
   `--functions REGEX`, `--function ADDR_OR_NAME_REGEX`, `--strings REGEX`,
   `--xrefs REGEX` (maps code refs to containing functions), `--search REGEX`
   with context. `god`, `missionorder`, `god_g999_Base`, etc resolve by short
   module name. Note Ghidra exports cross-module/private exports as
   `main_<NID>`/`god_<NID>`; locate callers by searching those names.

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
- Master-link fields `0x14` (store selector + 2048-byte block offset) and
  `0x18` (master span) were confirmed from `FUN_810189b4`/`FUN_81017f88`: patch
  `god_menu.res` links `(0x40135a83, 0x1211d0)` -> package.rdp @ 0x9ad41800;
  patch `god_game.res` links `(0x40134c47, 0x6b92b0)` -> package.rdp @
  0x9a623800 (7,049,904 bytes) and patch `god_g999_Base.res` ->
  `(0x400c93ba, 0x766220)`. Patch envelopes contain only directory tables;
  inline selector C/D payloads with offsets beyond the patch span resolve
  inside the linked master envelope (e.g. `skill.kst` now reads and parses).
  `vita_res.Res` handles this routing and tests cover it.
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
- KST <-> module binding solved: **module archive prefix = `mission_id % 10000`**.
  All 955 KST rows resolve to exactly one of the 735 numeric modules in
  `god_game.res` group 0 (13 modules are referenced by no KST row). Examples:
  10815 -> `815_Dam_NormalRank07.res`, 20853 ->
  `853_EDEN_after_DlcChallenge25.res`, 31298 ->
  `1298_EDEN_after_DlcChallenge675.res`. `GameTree.mission_module` and tests
  updated.
- KST row layout confirmed from `god` module `godDB_copyMissionFromDB`
  (`god_D01741C9` @ 81017532) + eboot `kst.c` accessors:
  - KST header: `kst1`, u32 version=0 at +4, stride +8, count +0xc, bitmap
    offset +0x10, rows offset +0x14. Bitmap: page count + max ID, then pages of
    36 bytes (`rank_start` + 8 mask words, 256 IDs/page). Accessors in eboot:
    `main_7E6FD23D`@81003038 open (magic+version), `main_71D1F6DE`@81002f10
    fetch row pointer by key, `main_132AA654`@81002fa2 fetch row by index,
    `main_899A2539`@81002fe8 string copy / `main_3EA459E5`@81002fda variable
    element pointer; rank helper `FUN_81002e22`/`main_68DD57A1`@81002eaa.
  - `mission.kst` row: u16 ID +0x00, u16 time limit +0x02, bytes +0x04 type,
    +0x05 variant, +0x06 rank, +0x07 field map; u16 fixed fields +0x08..+0x1b
    (notably +0x16 varies per mission, +0x18=1032, +0x1a=515 in all sampled
    rows); +0x1c 32*u16 IDs (e.g. 65501 sentinel or equipment_enhancement.kst
    keys like 1993/3857); +0x5c/+0x7c/+0x9c three 32-byte int8 arrays;
    +0xbc..+0xe7 fixed fields; +0xe8 u8 count; +0x11c/+0x120/+0x124/+0x128/
    +0x12c/+0x130/+0x134 are u32 variable offsets (u16 length prefix + payload;
    +0x124 title, +0x128 description, +0x12c field name, +0x130 objective,
    +0x134 extra label, +0x11c u16 enemy icon ID array). +0x0c/+0x16 field
    meanings still open (not required for module lookup).
- Other KSTs: `equipment_enhancement.kst` parses (stride 40, 2012 rows, contains
  1993). `oracle_chip.kst`/`oracle_chip_no_ag.kst` headers have stride 64,
  count*stride + rows_offset = file length + 1 (validation anomaly to resolve);
  `oracle_cell.kst` (stride 20) fails row-ID bitmap validation; `skill*.kst`
  read errors on `Res.read` inline extents exceed resource (parser edge case).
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

## 2026-12-20 editor build 00.02

- Fixed startup sceGxm/VitaGL crash: initialize with
  `vglInitExtended(2 MiB, 960, 544, 8 MiB, SCE_GXM_MULTISAMPLE_NONE)`,
  `vglWaitVblankStart(GL_TRUE)`, and `sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG)`
  before `ui_init`/GL calls. Map atlas changed to power-of-two 2048x1024.
- Added `enemies.vdb` (2,518 donor enemy classes from 722 modules) and runtime
  Enemy Database browser.
- Added enemy class detail editor (3-language display name, 4-player HP, entry
  limit, family, genus) and spawn/encounter editor for `quest_flow.tr2`
  (all 20 columns inspectable; scalar fields + spawn volume editable; volumes
  parsed from `geometry_volume.gmvl`).
- Compiler (`rb_game_build`) now applies generic TR2 overrides to all 3
  localized copies (en_base, en_trig_group) or shared tables, recompresses each
  changed table, updates all TOC entries, and repacks the module envelope into
  `patch.rdp` + the relinked chain. Host test verified HP override in all 3
  locales and quest class/number/volume overrides.
- Output: `/storage/emulated/0/GEB_TOOLS/GE2RBMission/GE2RBMission-00.02.vpk`
  with `data/{catalog.vcat,maps.vmap,resources.vdb,enemies.vdb,controls.vbtn}`.
- Still open: cross-module enemy replacement/model archive import, quest row
  add/delete with prerequisite remapping, physical Vita gameplay retest.


## 2026-12-20 editor build 00.03 — custom clone modules + mission order

- Mission module lookup fixed to real game path: KST row `+0xe0` ->
  `MissionModuleID_tbl` -> `god_game.res` group-0 slot (also in Python
  `GameTree.mission_module`).
- Clones now get isolated donor-copied module archives named
  `<ID>_<FIELD>_Custom<NN>` (generation order), rewrite embedded TR2 labels
  (`data-GameData-mission-...`), reuse the 13 unused stock module slots,
  append new `MissionModuleID_tbl` words, and point clone KST row `+0xe0` at
  the new table index. Donor edits no longer leak into clones; field assets
  (`.fpth`, `.nas`, `.stbl`, `gmvl`, etc.) stay preserved.
- Clone IDs moved to free `30000..31298` range (Mission Order ignores
  10000..19999); old drafts migrate on load. Clone rows use type 2/category 7
  and the compiler rewrites `source_code_text.tr2` row 1096 to UTF-16LE
  `Custom Missions` in all 3 locales.
- `tools/build_ge2rb_patches.py` produces guarded FSELF `missionorder.self`
  (3 empty-category branch guards) + `self_auth.bin` with FAGDec authority
  `0x210000101cca0315` under `GEB_TOOLS/GE2RBMission/patches/PCSE00789/01.01/`.
- EBOOT survival audit: chains are stored in KST row `+0x102/+0x110/+0x112`,
  so no EBOOT patch is required; demonstrated stock chains 20857, 20900 etc.
- Host validator `tests/host_validate.py` passes with `tests/host_rb_test.c`;
  `tests/test_ge2rb_formats.py` passes. Output build version bumped to 00.03.


## 2026-12-20 editor build 00.04 — crash and workflow fixes

- Fixed psp2core crashes: removed 207 KiB `RbEncounter` and 49 KiB `RbEnemies`
  stack locals from main/enemy/spawn/detail/build paths (heap-allocated),
  removed 64 KiB stack buffer in `copy_stream`, shrank `RbTr2` type columns,
  set main thread stack to 1 MiB. Earlier crash dumps in
  `/storage/emulated/0/GE2RB/logs` were build 00.03 app crashes.
- Fixed uninitialized encounter cleanup in `reload_encounter`, clone drafts
  using donor module for enemy/spawn loaders, rank display/filter off-by-one,
  browser button mapping (Triangle clone, Select/Start build), and prevented
  cloning non-catalog clones.
- Build now updates the Result module's copied `mission.kst` tables as well as
  default_db, and `data/` carries `missionorder.self` + `self_auth.bin`; the
  app auto-installs the executable override into rePatch during Build.
- Added multi-mission sample checks and Result KST verification to host and
  format tests.


## 2026-12-20 editor build 00.05 — Mission Order UI, class/spawn/BGM editing

- Map banner atlas UVs fixed to exact 384x96 pixel fractions on the 2048x1024
  `Base_Mission_Wallpaper.gxt` layout (one properly cropped banner per mission).
- `catalog.vcat` format 02 adds mission-order category (`mission.kst` row
  `+0xf0`); runtime catalog parser reads byte 15 as `category`.
- Browser rebuilt as the Mission Order hierarchy: order -> rank -> mission
  list, with Standard Mission, Hard Mission, Extras, Special, GE2RB Missions,
  Special Missions and Custom. Empty/RNG-locked ranks are dimmed; Custom lists
  draft clones (also visible under Extras > Custom Missions in game).
- Enemy editor supports class replacement from the donor database (all class
  TR2 tables 0..8/12 plus donor model `.res` and `state_meta_info.emi` imported
  through extended module group-2 directories and remapped `EnemyList_tbl` /
  `Smi_tbl`), class deletion (spawn rows removed, remaining class IDs and
  `enemy_entry_table` wave references remapped) and restoring the original
  class. Duplicate final roster behavior names are rejected.
- Spawn editor supports deleting individual `quest_flow` rows (prerequisites
  referencing deleted rows are cleared) and restoring them; preview applies
  deletions/class remaps in memory.
- BGM editor edits all five module `FieldBgm_tbl` slots with track picker and
  preview; compiler appends updated group-5 words for stock and clone modules.
- Build now runs in a worker thread with progress phases, elapsed/estimated
  time, Circle cancellation before publish, staged-output cleanup on cancellation
  or failure, and a final result screen. Host hook API `rb_game_build_ex`.
- Project format 03 includes class ops, BGM slots and deleted quests; format 02
  projects migrate automatically on load. Rank edits on normal missions also
  update Mission Order category (`+0xf0`).
- Verified: host feature build + `tests/host_validate.py` (class replace/delete,
  spawn delete/remap, BGM, custom clone, Result KST), `tests/test_ge2rb_formats.py`,
  `make vita` (VPK 00.05).

## 2026-12-20 editor build 00.06 — enemy add/MS lists, quest rules, LSD editing, clone identity

- Enemy list and database now sort by `MS_...` model identity and support
  Up/Down plus L/R paging. Enemy screen adds `Select` to add a donor class,
  `Square` replace/restore, `Triangle` delete/restore, and live preview of
  effective class IDs; class roster capacity supports up to 12 classes.
- Cross-field donor model imports rewrite `Zako/Boss/Common/WaniAngry.fpth`
  and `PointNameList_tbl` patrol/feeding `.stbl` payloads to the destination
  field's cached assets instead of preserving donor routes.
- Quest-flow editing uses legal choice lists (conditions/states/booleans),
  a model-sorted spawn class picker, and volume picker; the compiler validates
  scalar ranges/choices/volumes/classes/timers, remaps prerequisites when
  rows/classes are deleted and rejects missions without a goal/spawn row.
- Link Support Devices: two mission slots are confirmed in `mission.kst` row
  `+0xec`/`+0xee` (article IDs); `article_nodbg.kst` type-21 device rows hold
  seven attack values at `+0x20..+0x2d` and up to three `lsd.tr2` row IDs at
  `+0x3e/+0x40/+0x42`; `lsd.tr2` has 202 stock rows and `lsd_str.tr2` is
  localized. The new editor selects stock devices or edits custom attack/effect
  values; build assigns free stock article IDs, appends lsd rows >202, rebuilds
  all three localized article/lsd_str tables, patches Result and Base lsd.tr2
  copies and writes both mission slots into mission KST.
- Clone identity: module label now uses `<clone ID>_<field>_CustomNN`, module
  `Version_str` is `"4\0"`, `Parameter_tbl[0]` is synchronized to the edit
  timer and `EventScript_tbl` is cleared to `0xffffffff`; KST clone rows clear
  donor flags/prerequisites/continuation fields; `mission_dlc_ext.tr2` receives
  a version 4/type 7 clone row and `default_dlc.res` is relinked through
  `god_menu.res`.
- Project format 04 stores 12 class ops and LSD slots/custom data; format 02/03
  drafts migrate automatically. Per-edit disk reloads were replaced by
  filtered in-memory TR2 override refresh to remove lag spikes.
- Verified: host feature build + `tests/host_validate.py` (clone identity/DLC
  ext/KST sanitization, cross-field fpth/stbl adaptation, add/replace/delete
  classes, quest remap, BGM, stock/custom LSD in Result/Base/article/lsd_str),
  `tests/test_ge2rb_formats.py`, `make vita` (VPK 00.06).


## 2026-12-20 editor build 00.07 — large-file I/O, full tables, rewards/icons, field swap, loop detection

- Fixed Vita 32-bit `off_t` failures: `rb_game.c` now opens `package.rdp` /
  `patch.rdp` with `sceIoOpen` and reads resource ranges with 64-bit
  `sceIoLseek` (`read_file_range`), with host 64-bit stdio fallback. This fixes
  `Cannot parse article_nodbg.kst` in Link Support Devices and
  `Cannot read default_dlc.res from god_menu.res` during build (both offsets
  are above 2 GiB).
- Generic enemy/encounter table editor: `Cross` on a class opens all present
  class tables (`en_base`, `en_atk`, `en_def`, `en_trig_group`, `en_mat`,
  etc.) with column/array/string editing; replaced/added donor classes open
  the donor-scoped editor. Scoped `RbOverride` records store
  `donor_mission`/`donor_class`/`locale` so donor and per-language display-name
  overrides compile correctly. `en_base_append_material_id` /
  `en_base_append_material_weight` are editable.
- Mission rewards editor (`mission.kst` +0x1c IDs, +0x5c weights, +0x7c
  quantities, +0x9c extra, +0xe8 count) using `article_nodbg.kst` names;
  mission enemy icon array editor (`+0x11c`); clones always rebuild KST rows
  from their declared donor so old clone icons/rewards cannot carry over.
- Field changes now swap field assets from a stock module of the target field
  (`col.ml`, `NPC.fpth`, `geometry_volume.gmvl`, `Field_*.ixo`, `npc_hub.tr2`,
  `dig.tr2`), update `FieldID_tbl`, and adapt embedded model routes/patrols;
  changing the field marks the module dirty for stock missions.
- Project format 05 stores the new reward/icon arrays; format 02/03/04
  migration has explicit legacy structs (`RbEdit02/03/04`, format04 size
  17884 static-checked), `.prev` backups and recovery from `.prev`/`.first`
  with truncated-record recovery.
- BGM loop detection: build script parses RIFF `smpl` loop points into
  `resources.vdb` format 02 (`GE2RBA02`, 232-byte records; 183/307 looped).
  `audio.c` calls `sceAtracSetLoopNum(INFINITE)` only for looped tracks and
  the BGM list/picker show `[LOOP]`.
- Build robustness: `rb_kst_build` drops stale custom clone rows (type 2 /
  variant 4 / category 7 in 30000..max_id) before rebuilding; clone edits
  overwrite stale clones from their donor row; `mission_dlc_ext.tr2` drops
  stale clone rows; trailing `_Custom` module-table entries are trimmed.
- Loading progress: bottom-right loading bar callback wired for game chain
  open, enemy database load (0..12), Link Support Devices and article KST;
  build version bumped to 00.07.
- Verified: `python3 -B tests/test_ge2rb_formats.py`, host build +
  `tests/host_validate.py` (adds reward/icon/donor-override/en_atk checks),
  rebuild from previous output as base, user project format 04 -> build
  (clone field 13->54 asset swap), `make vita` (VPK 00.07).
- Next: on-device/Vita3K smoke test of 00.07 (loading bar, Link Support
  Device, reward/icon editors, build of the saved user project), then commit.


## 2026-12-20 editor build 00.09 — post-stock clone identity, real Aragami icons, timer seconds

- Clone allocation now uses the real Mission Order/identity layout: editor
  clones migrate from old 30xxx holes to post-stock IDs (`31299+`), KST bitmap
  max/pages are rebuilt for IDs above the old max, each clone gets a unique
  Mission Order key at row `+0xe2` (`1604+` clone ordinal) and unique clear
  flag at `+0x16` (`803+` clone ordinal). `catalog.vcat` now reads order from
  `+0xe2`; `mission.kst` row `+0x11c` is documented as the support-NPC class
  array, not enemy icons.
- Project format 06 stores the expected-enemy Aragami card list (`+0xf8`
  count 1..5 + `+0xf9` frame bytes); formats 02–05 migrate automatically.
  Legacy 05 `+0x11c` mislabelled edits are dropped on migration. Saves write
  `GE2RBD06`, preserving the old 42756-byte record layout for 05 parsing.
- Real enemy icons: `AvatarCard_Aragami.gxt` decoded to `data/icons.vdb`
  (97 96x44 cards, frame 96 = UNKNOWN placeholder) and loaded as an RGBA
  texture atlas. Mission browser shows real Aragami cards; the icon editor
  has add/remove list controls plus a 97-card visual preview picker.
- Tick-based `quest_flow` elapse timers (columns 0/4/7) display ticks plus
  seconds at 30 ticks/sec in the row editor and validation messages.
- Verified: host build + `tests/host_validate.py` on pristine 5 MiB input
  patch and on the already-patched 16 MiB tree (stale `30000` clone stripped;
  new clone `31299` gets order `1604`, clear `803`, module index `722`), plus
  `tests/test_ge2rb_formats.py` and `make vita` (VPK/data 00.09 published to
  `/storage/emulated/0/GEB_TOOLS/GE2RBMission`).


## 2026-12-20 editor build 00.10 — fix build-thread SceGxm crash and stale 30000 catalog row

- Crash analysis of `psp2core-1797763833-...psp2dmp` (gzipped ELF core):
  faulting main thread PC was inside SceGxm while rendering
  `ui_compile_progress`; the `ge2rb_build` worker stack showed
  `loading_overlay_cb` -> `ui_begin`/`ui_present` -> `glDrawArrays` called
  from `encounter_load_slot`/field-asset caching. Two threads were issuing GL
  commands simultaneously, producing the SceGxm `Cause 0x00030004` abort.
  Fix: `loading_overlay_cb` now ignores calls from non-main threads
  (`sceKernelGetThreadId`), and `do_build` clears both game/enemy load
  progress callbacks around the worker build and restores them afterwards.
- Stale `30000` custom mission in the list came from `catalog.vcat` being
  generated against an already-patched live KST containing the old
  type 2 / variant 4 / category 7 clone row. `build_catalog` and
  `build_enemies` now reject stale custom clone rows/modules, and the editor
  browser `catalog_is_stale_custom_clone` guard hides them even if loading an
  older catalog. Catalog now has 955 stock rows (31298 max).
- Verified: host build + `tests/host_validate.py`, `tests/test_ge2rb_formats.py`,
  catalog generation against both clean and already-patched trees yields 955
  missions with no custom rows, and `make` publishes 00.10 VPK/data/patch to
  `/storage/emulated/0/GEB_TOOLS/GE2RBMission`.


## 2026-12-20 editor build 00.11 — survival mission creation/viewing, field FPTH/STBL fallback

- Survival chains decoded from EBOOT (`FUN_8104478e` / `getSurvivalDBMissionCntx`):
  root row `+0x110` = additional phase count (phase 1 is root itself), `+0x102`
  = up to 7 u16 phase 2..N mission IDs in order, `+0x112` = flag byte (1 on
  current roots/phases; 2 on legacy base roots). Stock hidden phases use
  category `256 - root_category` (241..254) and flag 1. Mission Order builds
  survival context count+1 and phase list from these fields.
- `catalog.vcat` format 03 adds chain count, flag and 7 phase IDs per mission.
- Project format 07 (`GE2RBD07`) adds `survival_dirty`, count, flag and 7 phase
  IDs per draft; formats 02–06 migrate automatically.
- Editor: added bottom **Create Survival Mission / Survival Mission Chain**
  row after Mission BGM. Survival screen shows P1 current mission and phase
  order IDs/titles; Select adds free missions, Cross replaces, Triangle
  removes, Square links with minimum 2 phases (max 8 total), Start clears.
  Picker locks stock chain roots/phases, saved draft roots/phases, hidden
  phase categories and 10xxx hidden missions. Opening a linked phase shows its
  owner/phase number instead of allowing relinking.
- `rb_kst_build` validates/writes root chain fields, rejects duplicate or
  already-linked phases/roots, and converts linked phase rows to hidden phase
  category/flag so they cannot be entered standalone. Runtime allocation stays
  stock-compatible; no EBOOT survival patch needed.
- FPTH/STBL fallback: `adapt_model_to_field` now substitutes any usable field
  route when the donor profile's named `.fpth` is missing, and
  `field_cache_any_point` falls back to any cached patrol/feeding `.stbl` pair
  instead of requiring the exact enemy profile.
- Build size: added survival UI exceeded the 0xe0000 text segment headroom at
  -O2; switched target compile flag to `-Os` (text ~0xd55a0, ~43 KiB spare).
- Verified: host build validation (adds survival root 567 -> phases 568/569
  category 254 checks), `tests/test_ge2rb_formats.py`, `make` publishes 00.11.


## 2026-12-20 editor build 00.12 — preload KST copies, story-clone cleanup, mission-20647 hunt

- Identified the always-repeating City of Mercy mission from the enemy hints
  `MS_002C_ice / MS_004C_fire / MS_006C_thndr / MS_015N_crocodile`:
  mission **20647 "Banquet of Beasts"** (field 4 City of Mercy, module
  `647_Building_NormalRank07.res`).  Root cause of custom missions booting
  that stock mission / reporting `unable to load mission.kst`: six
  `mission.kst` copies exist in the active resource chain:
  `default_db.res`, `god_g998_Result.res`, `god_m001_Title.res` (inline slot
  19 referenced by its group-5 `PreLoadTr2_Tbl` = 19), `god_g001_Demo.res`,
  `god_gx000_mission_viewer.res`, plus the Title archive's own
  `default_db.res` entry pointing at the original package blob. Build 00.12
  patches all of them (and the Title default_db reference now points at the
  rebuilt `default_db.res` block).
- Clone cleanup from story missions: `rb_kst_build` now picks a matching
  free mission reference (base ID < 10000, same field/category; e.g.
  20647 -> free mission 651) and copies its free unlock/flag values
  (`+0x0a`=0xFF, `+0xea`) and support-NPC array (`+0x11c`, 11 entries instead
  of story mission's 45-character full cast). Clone module build copies the
  free reference module's `FieldBgm_tbl` (e.g. track 12 instead of story
  track 200) and `Parameter_tbl` (preserving clone timer and explicit user
  BGM), after reparsing the live module directory so group-2 enemy additions
  remain valid. Field-template selection prefers free base missions over
  story modules.
- Tests: host validation updated to add story clone 31300 (donor 20647),
  verify sanitized KST NPC array/BGM/Parameter values, verify Title/Demo/
  viewer/Result and Title/default_db KST copies all include custom rows, and
  keep survival/reward/icon/field checks passing. `make` publishes 00.12.


## 2026-12-20 editor build 00.13 — fix Title preload compression loop and cold BGM open

- Vita3K log `god_m001_Title` loop:
  `resfileReadCompressedFile/blockzipUncompress error` on `god_m001_Title.res`
  was caused by appending new inline KST blobs to a **master-linked patch
  Pres envelope** and patching selector-C offsets beyond `data_start`. Those
  offsets resolve through the package master envelope in the real loader (even
  when `span` grows), so the game read unrelated master bytes and looped on
  blockzip failure. All preloaded KST copies (`Title`, `Demo`,
  `mission_viewer`, `Result`) now reference standalone locale blobs appended
  as selector-6 `patch.rdp` blocks; the child patch envelopes stay original
  size/directory-only, and Title's `default_db.res` reference points at the
  rebuilt default_db block. Host validation asserts selector-6 entries with
  `units < expanded`.
- Cold-start BGM editor failure ("cannot preview/edit BGM unless build has
  run"): `open_bgm_screen` called `reload_encounter` without opening the game
  resource chain, so `mission.kst` was not loaded on first access. `reload_encounter`
  now calls `ensure_game` automatically; BGM preview works without a prior
  build/enemy-db load.
- Verified host build + `tests/host_validate.py`, `tests/test_ge2rb_formats.py`,
  `make` publishing 00.13.


## 2026-12-20 editor build 00.14 — correct multi-locale TOCs, module directory integrity, free-twin clones, diagnostics

- Root causes fixed for custom missions still loading a stock/story mission:
  1. `MissionModuleID_tbl` was appended after `god_game.res`'s old
     directory/data_start boundary in a master-linked envelope, so the game's
     loader read unrelated bytes instead of the new module-slot word. It is
     now extended by rebuilding all three stored locale directory tables
     (`extend_mission_module_table`), inserting the new words after each
     table, shifting subsequent directory bytes, and updating header table
     descriptors, group-directory offsets, TOC `names_ptr` arrays and inline
     group-5/6 locations in every locale. Verified every locale resolves all
     725 words and the clone module slot.
  2. `module_add_group2_entries` assumed every inline selector-C payload lived
     at/after old `data_start`. Mission modules store group-5/6 tables
     (Parameter/FieldBgm/EventScript/ScriptTr2Field/Table_Musen_*) inside the
     wire directory region; rebuilding it left dangling offsets and corrupted
     those tables (e.g. Parameter_tbl bytes turned into garbage, EventScript
     lost `0xffffffff`). All inline payload slices with old offset < data_start
     are now copied/relocated and their TOCs updated; host tests assert all
     locale Parameter/Musen/group-6 tables survive field-swap + class-import
     appends.
  3. `patch_table_blob`/`patch_group5_words` now snapshot every locale TOC
     entry before appending (avoiding stale `mod->data` pointers after realloc)
     and write explicit inline selector C. Non-localized tables patch all
     three locale TOCs; localized tables patch only their own locale entry.
     `default_db.res` KST patches also use explicit selector C.
- Story/free identity correction: free missions are 20000..29999 rows with
  `+0xea==0`; story versions are <10000/30000+ rows (560/20560,
  31298/21298, ...). The previous reference search used IDs <10000 (actually
  story rows) and fallback `+0x0a=0xFF`, causing clones of free/story twins
  to inherit story flags/briefings. `rb_kst_free_reference_id()` now prefers
  the free twin in the exact same module index `+0xe0`; story clones start
  from the free row, force `+0x08=1/+0x0a=0/+0xea=0`, clear story pointers
  `+0xbc..+0xdf`, and substitute free-twin localized strings only for fields
  the user did not edit. Clones of already-free missions (e.g. 20647) keep
  their own strings/BGM/Parameter module defaults. The editor browser hides
  story duplicates and remaps story selections to their free twin; loaded
  old drafts are sanitized and logged.
- Logging: editor.log now records clone creation/remap/donor title, loaded
  draft summaries, sanitized story strings, build draft list, clone module
  plan (donor/module/slot/table index/free reference), rebuilt KST blob sizes/
  blocks, every preloaded `mission.kst` copy target, custom module builds,
  DLC extension updates, MissionModuleID_tbl growth and final OK/failure.
- Added host regression: third clone 31301 (donor story 31298, free twin
  21298, field 54, class import, user BGM) asserts free-twin briefings in all
  three locales, clone flags, three-locale module tables, preserved
  Parameter/Musen/group-6 inline data, all-locale `MissionModuleID_tbl`
  entries and all-locale DLC extension rows. Also validated user format-07
  project `31299` with clean output. `make` publishes 00.14.


## 2026-12-21 editor build 00.15 — mission-start crash, UI lists/lag, module naming, DLC checks

- Root cause of the build-00.14 mission-start crash (Vita3K log assert
  `src/fw/res.c 2878 resFilePath : Locator=0x00000000` in
  `FUN_810186be` right after loading `god_g000_Field`): the game marks
  group-2 placeholder entries as unused when their TOC `names_ptr == 0`
  (`FUN_810180c8`). Rebuilding the custom module directory had assigned a
  non-zero `names_ptr` to every zero-part entry, so the clone module's group-2
  slot 0 (`expanded=0x11c0000`, `location=0`) was not skipped and the loader
  tried to read locator 0 during mission entry. `module_add_group2_entries`
  now keeps `names_ptr=0` for zero-part entries; rebuilt user project module
  `1290_Spiral_tree_39_Custom01.res` has placeholder TOC bytes identical to
  stock `1290_Spiral_tree_39_DlcChallenge67.res` in all three locales, and host
  validation asserts this invariant.
- Custom module identifiers now reuse the four-digit `XXXX` suffix of the
  free-mission donor ID instead of printing the full clone/stock ID: donor
  21290 -> `1290_Spiral_tree_39_Custom01.res`; story donor 31298 resolves via
  free twin 21298 -> `1298_EDEN_after_Custom01.res`; donor 562 ->
  `562_Park_Custom01.res`. Embedded TR2 labels are rewritten from the old
  donor module identifier to the new identifier.
- Story/free mission lists fixed: the editor no longer hides IDs 10000–19999
  or story rows that have a free twin. All stock story and free variants are
  listed, sorted by the KST Mission Order key `+0xe2`, with an L/R cycle for
  ALL/FREE/STORY (default ALL) on the order, rank and mission screens; story
  clones still resolve defaults/strings/module references through the exact
  free twin. Survival phase picker also stops hiding story twins.
- Mission Order/rank screen lag fixed: rank/order counts were recomputed per
  frame with an O(n²) `catalog_free_twin` scan (roughly 90M iterations per
  frame on the order screen). Counts are now cached in `refresh_order_counts`
  and invalidated only when drafts/catalog/filter change; `catalog_free_twin`
  is only used for clone/default resolution and requires exact attribute
  match instead of an arbitrary prefix fallback.
- DLC and log fixes: `mission_dlc_ext.tr2` build now verifies all stored
  locale TOC entries were patched (all 3 in PCSE00789) and logs the real
  count/size; reference `build_dlc_ext`/`compiler.js` behavior confirmed
  version 4/type 7 custom rows across the multi-locale table. Newlib `%zu`
  format strings in `rb_game.c` and `keyboard.c` were replaced with cast `%u`
  formatting so keyboard captions and build/KST/DLC/module log arguments no
  longer render as `zu` or shift subsequent values.
- Verified: `tests/host_rb_test.c` + `tests/host_validate.py` (updated custom
  module names plus placeholder TOC assertion for all locales),
  `tests/test_ge2rb_formats.py`, user format-07 project rebuild inspection
  (module label, placeholder bytes, DLC rows all 3 locales), and `make`
  publishing `GE2RBMission-00.15.vpk`.


## 2026-12-21 editor build 00.16 — free-range clone IDs, field54 swap crash fix, model retirement

- "Copied free mission turns into a story mission": game MissionOrder parser
  uses `god_5DDF4922(id)` which returns 1 only for IDs `20000..29999`; build
  00.15 allocated clones at `31299+`, so both MissionOrder UI and the editor
  variant filter treated them as story missions. Clone IDs now live in the
  free-mission `20000..29999` range after the highest stock free mission
  (`21312` -> new clones `21313+`); `rb_kst_build` accepts/validates that
  range and all stale-clone filters detect the `type2/variant4/category7`
  signature in any ID range instead of requiring `30000+`. Saved project
  load migrates old `30000+` clone IDs to free slots, remaps survival-chain
  phase references to the new IDs, and saves the migrated project.
- Follow-up crash when cloning field-67 mission 21290 with field changed to
  54 (`resGetInstUrid URID(Label)=0xffffffff`, `mlInfoInit` invalid face,
  `kstOpenDatabase`/`searchKey` asserts): `swap_field_assets` appended the
  field-54 `Field_226.ixo` payload but `rb_res_rewrite_names` could not rename
  a multi-part label (`Field_239.ixo` is stored as name parts `Field_239` +
  `ixo`), leaving a mismatched map resource label; it also never reparsed
  the module after appends (stale directory pointers after realloc) and
  adapted/copied every `.res` model including unreferenced donor models.
  Added `rb_res_rename_label` for dotted labels, reparse after every asset
  append, restricted model adaptation to the active `EnemyList_tbl` roster,
  copied destination-field `FieldBgm_tbl` defaults, and retired unused old
  model/Smi group-2 entries (location/units/name pointer cleared with nonzero
  expanded size so the loader marks them unused like `g2:0`). Rebuilt user
  project (`21313`, field 54) now has `Field_226.ixo` slot 24, zeroed old
  model slot 4/Smi slot 28 placeholders, and no donor module reallocation
  bloat (module 3.53 MB rather than 6.70 MB).
- Verified host build/validation (all clones now `21313..21315`), format
  tests, and user-project rebuild inspection. `make` publishes 00.16.

## 2026-12-21 editor build 00.17 — Pres inline table repack (mission-start crash)

- Root cause of the 00.16 mission-start crash (`resGetInstUrid
  URID(Label)=0x001f0061` / `0x001e0060` from
  `god_g000_Field_0103E31E` case `0xe`): the engine Pres loader
  (`FUN_81017d2e` + `FUN_810180c8` in eboot) copies only the header plus the
  selected locale's directory-table region (`table_off .. table_off+table_size`)
  into memory, and relocates group-5/6 selector-C payload pointers relative to
  that buffer. Stock modules store all group-5 word tables and group-6 strings
  inside each locale's table region (before `data_start`). The editor's
  `module_add_group2_entries` and `patch_group5_words` moved replacement
  group-5/6 tables into the payload area after `data_start`, so the loader
  computed pointers outside its allocation and read stale heap bytes (the
  donor NPC-like `0x001f0061` sequence) as `DbList_tbl[0]`.
- Added `module_repack_inline()` / `module_finalize_inline()` in
  `src/PSVITA/rb_game.c`, run after all clone/stock module edits (including
  `apply_clone_reference_defaults`). It rebuilds each module Pres directory:
  header descriptors, per-locale group directories/TOCs/names, and all
  group-5/6 inline payload slices packed inside that locale's table region;
  group-2 local bodies are shifted to the new payload area with updated file
  offsets. Group-2 placeholder entries keep `names_ptr=0`; multi-locale
  descriptors, labels, and extended `MissionModuleID_tbl` payloads are
  preserved.
- Added layout regression assertions to `tests/host_validate.py` (including
  cloned 21313/21314/21315 and edited stock modules, plus `DbList_tbl` bytes
  in all locales) and `tests/test_ge2rb_formats.py` (stock module invariant).
  User-format-07 project `21313` rebuild now has module span 3,530,828 bytes,
  table regions ending at `data_start=0x4170`, all group-5/6 inline locations
  inside their locale tables, `DbList_tbl=(6..14)`, and field-54 assets intact.
- Verified `tests/host_rb_test.c` + `tests/host_validate.py`,
  `tests/test_ge2rb_formats.py`, and `make` publishing 00.17.

## 2026-12-21 editor build 00.18 — enemy path/stbl replacement, UI repeat/touch keyboard, survival phase edit

- Enemy movement/path bug on field 54 clone: `adapt_model_to_field` only
  replaced `Group2[path[0]+i]` and never renamed model group-2 entries, while
  Vita models such as field-54 `MS_106N_boxfish.res` use `Path_tbl=(1,0)` with
  `Boss.fpth` at slot 0 and `Zako.fpth` at slot 1 (same route data) and
  `PointNameList_tbl=(2,3)` with `1t5.stbl`/`nil.stbl`.  The old code left
  donor slot 0 (`Boss.fpth`) and stale `.stbl` labels from the donor field.
  `cache_field_assets` now caches every `*.fpth` by name from field models and
  stores `.stbl` labels/counts with each patrol pair; `adapt_model_to_field`
  replaces every existing `.fpth` slot with a destination route (matching the
  same name first, otherwise destination `Common.fpth`/profile fallback),
  replaces patrol `.stbl` payloads/labels (retaining `nil_` for empty feeding
  lists and checking feeding compatibility), and repacks the model Pres
  directory with name overrides.  Thus field 54 gilrufus/boxfish both have
  field-54 `Boss.fpth`/`Zako.fpth` data and `1t5.stbl`/`nil.stbl`; Common-only
  fields produce duplicate `Common.fpth` entries as stock models do.  Field
  changes now always mark stock drafts `enemy_dirty` on load when the stored
  field differs from the catalog mission field.  Host validation checks all
  active model route/stbl files against field 54 and field 4 references.
- UI scrolling: `poll_pressed()` now auto-repeats held Up/Down after 280 ms
  (75 ms interval) for lists/briefings instead of requiring rapid taps.
- Keyboard: added front-touch support (`SceTouch_stub`) for character grid,
  action buttons, and `Symbols`/`Shift`/`Caps`/`Delete` control buttons; added
  a one-touch `Clear` action; accelerated Circle/Delete hold repeat
  (progressive multi-character deletion) to fix slow backspace/clear lag.
- Survival chain: **R** on the Survival Mission Chain screen opens the selected
  phase mission in the editor while preserving the outer working draft/chain
  edits, saving a draft for hidden linked phases without unchaining them.
  **R** on the linked-phase screen now returns to editing that phase.
- Verified: `tests/host_rb_test.c` + `tests/host_validate.py` (including model
  inline-table layout and field route/stbl assertions), `tests/test_ge2rb_formats.py`,
  user-project rebuild inspections for field 54 (Boss/Zako + 1t5/nil) and field
  17 (duplicate Common + 1t4/nil), and `make` Vita build.

## 2026-12-21 editor build 00.19 — quest-flow row additions and spawn-rule validation

- Added synthetic quest-flow rows stored in existing format-07 override slots
  (`table=RB_TAB_QUEST_FLOW`, `column=254`, encoded `RbQuestRowDef` blob), so
  manually added enemy classes can be given their own spawn rows without a
  project format bump. `rb_tr2_apply_overrides` skips the synthetic marker;
  build (`apply_quest_flow_edits`) and preview reconstruct added rows, remap
  prerequisites/row IDs after deletions, and drop deleted prerequisites.
- Spawns UI: **Select** on the spawn list adds a spawn row for a chosen
  non-linked enemy class (defaults: goal, count 1, immediate start/climax,
  defeat-spawn end, first field entry volume) and opens the rule editor;
  Triangle removes added rows or marks stock rows deleted. Added rows can
  switch classes (count clamped to class entry limit) and edit volume/rules.
  Inactive condition/reserve columns are grayed and blocked; changing a
  condition neutralizes now-inactive overrides. Start prerequisites are edited
  as a removable six-slot row/state list (raw byte-array overrides via
  `rb_tr2_rebuild_raw` for inherited rows, blob fields for added rows), with
  automatic default prerequisite when enabling prerequisite start mode.
- Build validation now derives reserve pool from `Parameter_tbl` word 1
  (`48 / divisor`), class family/entry limit from donor/target `en_base`
  rows, and rejects disabled nonzero fields in added/edited rows, reserve or
  release without a pool, linked companion classes (113/118), spawn counts
  over class limits, family quotas outside the roster, missing/mismatched
  prerequisites, invalid condition/delay/timer values, bad added-row classes
  and malformed volumes. `geometry_volume.gmvl` scanning normalizes stock
  `FIX_Enemy_Entry_*`/`EP*_Enemy_Entry_*` names whose binary header byte was
  printable.
- Host regressions cover added quest row output (Q5), raw prerequisite array
  override/remap, exact field volume parsing, reserved-entry rejection,
  inactive added-row rejection, and over-limit spawn count rejection. Verified
  `tests/host_rb_test.c` + `tests/host_validate.py`,
  `tests/test_ge2rb_formats.py`, user-project rebuild, and `make` publishing
  00.19.

## 2026-12-21 editor build 00.20 — quest-flow preview/source ID mapping fix

- Fixed quest-flow jumbling after enemy class delete/add/replace: the live
  preview now mirrors build exactly, deleting class-removed quest rows,
  compacting surviving row IDs 1..N, remapping prerequisites and appending
  synthetic rows at final IDs. Explicit class overrides are no longer treated
  as deleted/remapped old class IDs during preview; they stay on the edited
  target slot like build.
- Added source/view quest ID mapping (`quest_view_to_source`,
  `quest_source_to_view`, `quest_source_present`) to `RbEncounter`. The spawns
  UI displays final compacted Q indices, resolves selected rows back to their
  stock/synthetic source ID for overrides, deleted flags and prerequisites,
  and reloads the full encounter view after every edit instead of applying
  overrides onto a mutated preview table. New spawn source IDs come from the
  next unused ID across all stock (including class-deleted) and added rows, so
  they can no longer collide with hidden deleted rows.
- Host regression covers preview class deletion with an explicit class
  override, row compaction, prerequisite cleanup/remap, added-row final IDs and
  source/view mapping. Verified host build/validation, format tests, and
  `make` publishing 00.20.

## 2026-12-21 editor build 00.21 — class IDs/list, quest picker label bug, guide panels, UI hardening

- Enemy roster list now sorts by effective class ID `C1..Cn` and displays the
  assigned destination class ID for original/replaced/added entries (donor
  `C` numbers stay only as donor metadata). Deleted classes are hidden from
  the active list and later IDs compact; **R** restores hidden deleted classes.
  Replace/add/delete status and confirmation messages use the effective class
  ID; adding reports the new assigned `C` ID; deletion spawn counts use the
  effective preview class ID. The enemy list footer was split so text no
  longer wraps over the status line, and Right/Left page keys are separate from
  the R restore action.
- Fixed quest-flow value picker mis-selection: Start and Climax pickers passed
  4 labels for 5 values (`{0,1,2,4,6}`), so selecting a label applied the wrong
  stored value. Labels now match all five values (`0 default`, `1 immediate`,
  `2 timer`, `4 ...`, `6 ...`) and the picker footer shows the exact raw value
  that Cross will apply. Class picker footer shows the effective class ID.
- Quest flow UI: rule editor uses clear field labels, a large right-side
  panel with full column key, description, allowed values/meanings,
  dependencies and raw column name; spawn list uses a right-side lifecycle
  and Q1/Q2/Q3 example guide; prerequisite editor includes a state guide and
  a worked `Q1 dies -> Q2 spawns` recipe in vacant space instead of tiny hint
  text. Footer lines are split to avoid wrapping into status text.
- UI/build stability: font cache recycling and the post-build transition now
  clear the coverage atlas, reset font size state and force a full glyph-atlas
  upload; build progress phase/message updates are protected by a lock so the
  main thread never renders a partially-written phase string; build worker
  stack increased to 1 MiB.
- Verified host build/validation, format tests, and `make` publishing 00.21.

## 2026-12-21 editor build 00.22 — quick quest deletion/text fixes

- Quest row deletion is now available with **Triangle in both the spawn list
  and the rule editor**, using one shared helper that removes added synthetic
  rows or flags stock rows deleted, updates dirty state, reloads the preview
  and leaves a clear renumber/save status message. Confirm dialog now shows
  Left/Right + Cross controls. Selection is clamped when returning from the
  rule editor after deletion.
- Added a full-size scrollable **quest flow guide** (R from spawn list) with
  larger 17 px text covering every column/state and the Q1->Q2/Q3 recipe;
  spawn-list shortcut panel, rule-editor guide panel and prerequisite state
  guide use larger fonts (14-15 px) and split footers to avoid tiny/crowded
  text. Left row list also uses 15 px text.
- Enabled `-ffunction-sections -fdata-sections` and `--gc-sections` for Vita
  linking so expanded guide strings fit back inside the segment layout.
- Verified host build/validation, format tests, and `make` publishing 00.22.

## 2026-12-21 editor build 00.23 — fix deletion when every row is filtered out

- Root cause of "delete says deleted but row remains": when class/row deletions
  left zero quest rows, `preview_filter_quest_flow` treated `!kept` as a failure
  and restored the original stock table. The UI then showed all original rows
  again and ignored further deletes. Preview now builds an empty TR2 table from
  the template columns when all rows are removed (mapping preserves stock source
  IDs so newly added rows still get safe source IDs). `built_rows_add_quest`
  supports appending to an empty template.
- Deletion now also allows removing the final draft row; the spawn list shows
  an empty-state message and **Select** can add a fresh row even with zero rows
  (previous code gated add on `t->count`). Added regression for class-deleting
  all stock quest classes -> 0-row preview -> adding synthetic row -> 1-row
  preview mapped to view Q1.
- Verified against user project `/storage/emulated/0/GE2RB/logs/project.bin`
  (deleted flags 2..6 + 5 deleted classes): preview now reports 0 rows instead
  of 6. Host validation, format tests, and `make` publishing 00.23 pass.

## 2026-12-22 editor build 00.24 — player count, entry points, US QWERTY keyboard

- **Player count** in the mission editor edits `mission.kst` row `+0x11c`
  support-NPC pairs. Solo writes an empty array; 4-player/NPC preserves a
  populated stock roster or emits the standard 45-pair `(1,0)..(45,0)` roster
  when the source row is empty (for example mission 20842, the stock
  `Solo Mission`). Existing mission labels remain user-editable.
- **Player/NPC entry points** reads and rewrites module group-6
  `StartVolumeName_str` as eight space-separated geometry names, mirrored to
  all three locale tables via the inline repack. Slots 1–4 are labelled NPC
  entries and slots 5–8 player entries; clones can override them independently
  from their donor.
- **Keyboard** replaced the 10x4 grid with US QWERTY rows (numbers,
  QWERTYUIOP, ASDFGHJKL, ZXCVBNM), a Symbols page, and matching touch and
  D-pad navigation while preserving Shift/Caps/Delete/Clear/Space/New line/
  Keep/Cancel behavior.
- Project format bumped to `GE2RBD08` (format 07 layouts migrate to 08 on
  load). Host regression covers KST roster mode switching, invalid counts,
  group-6 entry parsing/rewriting on stock and clone modules, and invalid entry
  names. Verified host build + `tests/host_validate.py`,
  `tests/test_ge2rb_formats.py`, `make vita` publishing 00.24.

## 2026-12-22 editor build 00.25 — compressed projects and smaller KST builds

- Read `/storage/emulated/0/GE2RB/logs/editor.log` and
  `editor.previous.log`. The supplied two-draft project was 86,232 bytes;
  project writes took about 0.1 seconds. The previous log's clone build took
  about 27 seconds, including KST/module work and compression. No save or
  runtime error was present.
- Benchmarked miniz level 6/8/10 on the three stock KSTs: level 10 saved only
  ~0.17–0.18% versus level 6 while taking ~60–70% more host CPU. Kept the
  balanced default instead of slowing all rePatch output compression.
- Project format `GE2RBD09` compresses the existing v08 fixed-record payload
  using zlib/DEFLATE, with explicit schema/codec/count/raw-size/packed-size
  fields and strict bounded decompression. Formats 02–08 still migrate on
  load. The supplied project round-trips byte-exactly and shrinks from 86,232
  to 2,322 bytes (97.3%).
- Project writes skip unchanged data. Changed writes stage and verify output,
  preserve `.first`, and rotate `.prev` only after successful staging. Recovery
  saves do not rotate a corrupt primary over the known-good backup. Tests cover
  failed backup staging and recovery writes.
- KST pool blocks are interned by exact bytes within each locale. Compared with
  the prior host build, compressed KST payloads shrank 17.5%, 11.1%, and 16.3%
  across the three locales. All 958 rows x 3 locale logical contents match the
  baseline exactly. `rb_blz4_decode` now inflates into its bounded final buffer
  instead of allocating/copying a temporary for every block.
- Verified `tests/test_project_format.py` (round-trip, malformed/truncated
  inputs, maximum project, storage recovery), `tests/test_ge2rb_formats.py`,
  host build + `tests/host_validate.py`, and `make vita` publishing 00.25.
