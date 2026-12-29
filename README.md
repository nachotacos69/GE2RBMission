# GOD EATER 2 RAGE BURST Mission Cloner/Editor (PCSE00789 01.01, PS Vita)

Build `00.25` is a standalone PS Vita homebrew editor for the North American
**GOD EATER 2 RAGE BURST** release (`PCSE00789`, APP_VER `01.01`). It uses the
GE2 Mission Editor Vita UI foundation (`vitaGL`, PVF fonts, US QWERTY on-screen
keyboard, persistent logs, staged rePatch output) with a new PCSE00789 backend.

## Using the build

Install `GE2RBMission-00.25.vpk` and copy the files from `data/` to
`ux0:data/GE2RBMission/` (the same folder stores logs, `project.bin` and future
backups):

```text
data/catalog.vcat          -> ux0:data/GE2RBMission/catalog.vcat
data/maps.vmap             -> ux0:data/GE2RBMission/maps.vmap
data/resources.vdb         -> ux0:data/GE2RBMission/resources.vdb
data/enemies.vdb           -> ux0:data/GE2RBMission/enemies.vdb
data/controls.vbtn         -> ux0:data/GE2RBMission/controls.vbtn
data/icons.vdb             -> ux0:data/GE2RBMission/icons.vdb
data/missionorder.self     -> ux0:data/GE2RBMission/missionorder.self
data/self_auth.bin         -> ux0:data/GE2RBMission/self_auth.bin
```

Enable **Unsafe Homebrew** in HENkaku settings. The editor reads the installed
base and update decrypted through the VitaShell `sceAppMgrGameDataMount`
approach (base `ux0:app/PCSE00789`, update `ux0:patch/PCSE00789`). Both trees
are read-only; the **Build** action publishes resources to `ux0:rePatch/PCSE00789/`
and also installs the bundled `missionorder.self` + `self_auth.bin` override
there when present.

On Vita3K / a combined decrypted tree, the editor falls back to
`ux0:app/PCSE00789` read-only, and external audio paths use `data_*` there.

## Controls and features

### Mission Order browser (v00.16)

The browser follows the in-game Mission Order hierarchy:

1. **Mission Order screen** — choose one of seven orders:
   **Standard Mission** (difficulty ranks 1–15), **Hard Mission** (1–15),
   **Extras** (special rank names, including **Custom Missions**),
   **Special** (difficulty ranks; empty/RNG-locked ranks are grayed out),
   **GE2RB Missions** (special DLC pack ranks), **Special Missions**
   (Survival/special ranks), and **Custom** (all visible draft clones).
2. **Select Rank screen** — Up/Down selects a rank; Cross lists its missions.
   All ranks are shown so missing/empty ranks remain visible and dimmed.
   **L/R** cycles the mission variant filter (**ALL / FREE / STORY**), which
   is also available on the order and mission-list screens. Story rows in
   every stock ID range (including 10000–19999) and free rows are both listed;
   by default **ALL** is selected. Mission lists are sorted by the game's KST
   order field (`+0xe2`).
3. **Mission list** — Up/Down selects a mission; the right panel shows exactly
   one properly cropped 384x96 map banner, localized title/field/objective,
   briefing preview and expected enemy Aragami card icons.
   **Cross** opens the editor, **Triangle** creates a custom clone (or deletes
   the selected clone draft), **Square** opens the 3-language briefing,
   **L/R** cycles ALL/FREE/STORY, **Select/Start** builds all saved drafts,
   **Circle** goes back. Rank and order counts are cached instead of rescanning
   the whole catalog on every frame, removing the Mission Order/rank screen
   lag.

Clone rows are type 2/category 7 (`Custom Missions`) so the same clones appear
under **Extras > Custom Missions** in-game and under **Custom** in the editor.
Holding Up/Down now scrolls lists and briefing text with controller key repeat
(initial delay about 280 ms, then repeated movement) instead of requiring
rapid tapping.

### Mission editor

- **Text keyboard**: the on-screen keyboard is now a US QWERTY layout
  (numbers, QWERTYUIOP, ASDFGHJKL, ZXCVBNM) with a Symbols page. It accepts
  front-touch taps on keys/actions/controls as well as D-pad/Cross input and
  preserves **Symbols**, **Shift**, **Caps**, accelerated **Delete**, **Clear**,
  **Space**, **New line**, **Keep** and **Cancel**. Holding Circle or touch
  Delete erases progressively faster for long briefings.

- Edits title, briefing, field name, objective and context in **three stored
  language bars** (`Lang 1:`, `Lang 2:`, `Lang 3:`) matching the three
  PCSE00789 locale tables. Cross edits with the US QWERTY keyboard; L/R scrolls.
- **Player count**: the mission editor exposes **Player count (solo /
  4-player NPC)**. It edits `mission.kst` row `+0x11c`: **Solo** writes an
  empty support-NPC roster, while **4-player/NPC** enables the mission's
  stock roster (or the standard 45-pair `(1,0)..(45,0)` roster for missions
  such as `20842` whose stock row is empty). If a mission label still reads
  `Solo Mission`, edit **Field name** as well.
- **Player/NPC entry points**: the mission editor opens the module group-6
  `StartVolumeName_str` payload and edits all eight geometry entry names.
  Slots 1–4 are labelled NPC spawn points and slots 5–8 player spawn points;
  the space-separated string is rewritten in all three locale tables on build.
  Names must match `geometry_volume.gmvl` entries such as
  `FIX_Event_Entry_0001`.
- Time, rank/difficulty and field ID are adjustable with Left/Right. Changing
  rank on a normal mission also updates its Mission Order category (`+0xf0`);
  hidden continuation categories (241–254) are preserved.
- **Enemies**: the mission roster is listed in effective class ID order
  `C1..Cn` (the donor enemy database is sorted by `MS_...` model); Up/Down
  selects, **Left/Right** pages, and each row shows its assigned class ID plus
  original / replaced / added state. Deleted classes are removed from the
  active list and later class IDs are compacted in order; **R** restores
  hidden deleted classes if needed. **Cross** inspects stats and edits
  localized display names (3 bars); **Square** opens the donor enemy database
  and replaces the selected class (all class TR2 tables plus donor model and
  `state_meta_info.emi` are imported into the target slot); **Select** adds a
  whole donor class as a new roster entry (assigned the next `C` ID); **Triangle**
  deletes the class with every `quest_flow` spawn row that uses it and remaps
  remaining class IDs and wave `enemy_entry_table` references. Controlled
  additions can grow the roster beyond nine classes up to the 12-class limit.
  Duplicate final behavior names are rejected at build time.
- **Cross-field enemies**: when a replaced/added class comes from another map,
  the imported model archive's `Zako.fpth`/`Boss.fpth`/`Common.fpth`/
  `WaniAngry.fpth` routes and `PointNameList_tbl` patrol/feeding `.stbl`
  payloads are rewritten to the destination field's assets (cached from the
  modules belonging to that field). Every existing `.fpth` entry in the model
  is matched by destination name (or replaced with the field's available
  route, e.g. `Common.fpth`), including duplicate same-name/same-data routes;
  the TOC labels and selected `.stbl` labels/payloads are updated to the
  destination field's entries (preserving `nil.stbl` for non-feeding models).
  The target module keeps its own field assets; changing a draft's field ID
  refreshes all active roster model paths on build, and older projects are
  rechecked on load for a changed field even if the enemy-dirty flag was lost.
- **Full enemy table editing**: **Cross** on an original class opens the
  class-scoped table browser (`en_base`, `en_atk`, `en_def`, `en_trig_group`,
  `en_mat` and every other present class TR2 table); columns, arrays and
  localized display names are editable field-by-field. **Cross** on a
  replaced or added donor class opens the same editor against the donor
  mission/class with donor-scoped overrides, so the imported class can be
  tuned before build. **Start** on the enemy screen opens all encounter
  tables for the module. Missing material/weight columns such as
  `en_base_append_material_id` / `en_base_append_material_weight` are exposed.
- **Mission field change**: changing the field ID from the mission editor now
  swaps field-specific assets (`col.ml`, `NPC.fpth`, `geometry_volume.gmvl`,
  `Field_*.ixo`, `npc_hub.tr2`, `dig.tr2`) from a stock module of the target
  field, updates `FieldID_tbl`, and adapts embedded enemy model route/patrol
  payloads to the new field instead of rejecting the build.
- **Rewards and enemy icons**: the mission editor exposes the 32 reward slots
  in `mission.kst` (`+0x1c` article IDs, `+0x5c` weights, `+0x7c` quantities,
  `+0x9c` extra bytes, with the count byte at `+0xe8` recalculated on build)
  with article names from `article_nodbg.kst` and manual/sentinel IDs. The
  expected-enemy card list at row `+0xf8` (count 1..5) and `+0xf9` (frame
  bytes) is edited as a list with add/remove controls and a visual preview
  picker. All 97 Aragami cards (frames 0..96, 96 = the stock UNKNOWN
  placeholder) are extracted from `AvatarCard_Aragami.gxt` into
  `data/icons.vdb`; the mission browser and picker display those real game
  textures. `+0x11c` is the support-NPC class array rather than enemy icons.
  Clones always rebuild from their declared donor row so old clone data never
  leaks into a new clone.
- **Link Support Devices**: two mission slots (`mission.kst` row `+0xec` and
  `+0xee`) can be set to none, any stock device article from
  `article_nodbg.kst`, or a custom device. A custom device edits seven attack
  percentages, one to three effects (start, duration, efficacy ID/parameter,
  target ID/parameter, condition ID/parameter, probability) and is validated
  against the PCSE00789 ranges. Build assigns free stock article IDs and
  private `lsd.tr2` rows, extends `article_nodbg.kst` and `lsd_str.tr2` in all
  three locales, updates both Result and Base `lsd.tr2` copies, and updates the
  mission KST row.
- **Spawns (`quest_flow.tr2`)**: browse rows, **Select** adds a new spawn row
  for a chosen enemy class (stored as a format-07-compatible synthetic
  override, so existing projects remain loadable) and opens its rule editor;
  **Cross** edits fields with legal choice lists for conditions/states/booleans,
  an MS_ model-ordered spawn-class picker (linked companion classes 113/118
  excluded), a roster-family quota picker, a `geometry_volume.gmvl` volume
  picker, and a prerequisite list editor (add/edit/remove up to six row/state
  pairs). Timer fields are checked against the mission timer, entry delays are
  1..6 (0/30/60/120/180/300 s), and spawn counts are limited by the selected
  class `en_base_entry_limit` (capped 16). Columns that are inactive under the
  current start/climax/end conditions or reserve pool are grayed out and block
  editing; build validation also rejects inactive values in edited/added rows,
  reserve/release flags without a reserve pool, family quotas outside the
  roster, invalid prerequisites, missing classes/volumes, and missions that
  would lose every goal/spawn row. **Triangle** deletes the selected spawn row
  in both the spawn list and the rule editor (added rows are removed
  immediately; stock rows clear later prerequisite references and remaining
  rows/prerequisites are renumbered and the list updates immediately);
  deleting every stock row shows an empty quest table and **Select** can add
  fresh rows from the template; **Square** in the spawn list restores
  explicitly deleted stock spawn rows; **R** opens the full-size scrollable
  quest guide. Larger 14-17 px guide text
  is used in the rule editor, prerequisite editor, spawn-list shortcut panel
  and full guide. Deleted rows,
  compacted row IDs, prerequisites and remapped class IDs are shown in the
  live preview exactly as they will be written, while edits are mapped back
  to the original/synthetic source row so class deletion/replacement no longer
  jumbles the list or drops edited values. The spawn list and rule editor both
  include a large guide panel describing the selected column, legal values,
  dependencies and the row lifecycle.
  **Quest flow quick recipe:** `Q1 dies -> Q2 spawns`: set Q1 Goal `1` and End
  mode `4` (Defeat spawned enemies); set Q2 Start mode `4` (Prerequisites) with
  prerequisite Q1 state `4` (Complete), End mode `4`, and the desired Entry
  delay (`1..6` = 0/30/60/120/180/300 s after Q2 starts). If Q3 should also
  appear after Q1 dies, give it prerequisite Q1 state `4` and its own delay;
  if Q3 should wait for Q2 to die, use prerequisite Q2 state `4`. State `3`
  Climax is not death/completion; state `4` Complete is finished.
- **Survival mission creation and phase chains**: the mission editor has a
  bottom **Create Survival Mission / Survival Mission Chain** row after
  Mission BGM. Phase 1 is the current mission; **Select** adds a free unlinked
  mission (up to 8 phases total), **Cross** replaces a selected phase,
  **Triangle** removes it, **Square** links/finishes the chain, and **Start**
  clears an existing chain. The screen shows every phase order mission ID and
  title, and opening a mission already reserved as a linked phase shows its
  chain owner and cannot re-link it. Linking writes KST row `+0x102` phase
  IDs, `+0x110` count (1..7, phase 1 is the root) and `+0x112` flag, and marks
  each linked phase row as a hidden phase (category `256 - root category`,
  flag 1) wherever it is edited in the builder. **R** on the survival chain
  screen opens the selected phase mission in the editor directly (even when
  it is a hidden linked phase), saving its draft without clearing/unlinking
  the chain; **R** on a linked-phase info screen returns to edit that phase.
  The picker excludes missions already used as a survival root/phase in stock
  data or saved drafts.
- **BGM**: five `FieldBgm_tbl` track slots are shown per mission; Left/Right
  steps the track ID, **Cross** opens the 307-track `GameBgm_tbl` picker,
  **Triangle** previews via `sceAtrac`, and the chosen IDs are written back
  into the mission module group-5 `FieldBgm_tbl` on build. Looped tracks are
  detected from each nus3bank RIFF `smpl` loop chunk (stored in
  `resources.vdb` format 02), marked `[LOOP]` in both BGM screens, and only
  looped tracks call `sceAtracSetLoopNum(..., INFINITE)`, avoiding the
  previous `0x80630017` errors for non-looping tracks.
- Mission editor **Start** saves the draft to
  `ux0:data/GE2RBMission/project.bin` format 09 (formats 02–08 migrate
  automatically on load). Format 09 compresses the record payload with a
  zlib-wrapped DEFLATE stream and records the schema, draft count, expanded
  size and packed size in a checked header. Format 08 added the player-count
  roster mode and eight `StartVolumeName_str` entry names; format 07 added
  survival chain root fields; format 06 added the expected-enemy Aragami card list alongside
  format 05's reward arrays, format 04's expanded class ops (12 slots) and
  per-mission Link Support Device slots/custom device data; the mislabelled
  legacy `+0x11c` edit is dropped during 05->06 migration.
  Saves keep `project.bin.prev` and storage keeps `project.bin.first`; the
  loader recovers complete drafts from truncated legacy files, or tries backups
  when a compressed file fails its size/checksum checks. Unchanged saves skip
  disk writes; backup replacement is staged and verified. Format 09 remains
  tied to the version-08 record layout, not a portable interchange format.
  Older editor builds cannot read format 09; keep a backup before downgrading.
- Clone allocation: every custom mission uses a free-mission ID in the
  `20000..29999` range after the highest stock free ID (current stock max
  `21312`, so new clones start at `21313`). The game's MissionOrder parser
  (`god_5DDF4922`) classifies IDs purely by that range, so `30000+` clones
  appeared as story missions; old saved drafts with `30000+` IDs migrate on
  load to free IDs with survival-chain references remapped. `rb_kst_build`
  updates the KST bitmap maximum/pages as needed, and assigns every clone a
  unique Mission Order key at `+0xe2` (`1604+` clone ordinal; the catalog now
  reads ordering from `+0xe2`, not the clear flag) and a unique save clear
  flag at `+0x16` (`803+` clone ordinal).
- Free missions are the 20000–29999 rows with `+0xea == 0`; story versions
  live below 20000 (including 10000–19999) or at 30000+ (for example free
  21298 vs story 31298, free 20815 vs story 10815, free 20560 vs story 560).
  The browser shows all stock story and free variants (default ALL, L/R
  filters FREE/STORY), and cloning a story row remaps to the free twin by
  module prefix. Story-mission clones start from the free row's fields, strings
  and support-NPC array `+0x11c`; any locale/field the user did not explicitly
  edit gets the free twin's localized briefing/title, and clone rows always
  use `+0x08=1`, `+0x0a=0`, `+0xea=0` (no story flag), clear story pointers
  `+0xbc..+0xdf`, and copy only free-mission module defaults (preserving an
  explicitly edited BGM and the clone timer). Clones of an already-free
  mission keep that mission's own strings/module defaults.
- Keyboard byte captions/logs use integer `%u` formatting instead of newlib's
  unsupported `%zu`, so capacity/counter text no longer renders as `zu` and
  subsequent log arguments stay aligned.

### Build and repack

- Build runs in a worker thread with a live progress screen showing the
  current phase, percentage, elapsed/estimated time and a **Circle cancel**
  action. Cancellation or failure removes staged files and preserves the
  previous rePatch output; publication happens only after verification, then
  a result screen reports success/failure, draft count and elapsed time.
  Long first-time loads (game resource chain, enemy database, article
  database, Link Support Devices) draw a bottom-right loading bar so the
  editor does not appear frozen.
- Large resource reads (`package.rdp` is >2 GiB and offsets such as
  `article_nodbg.kst` / `default_dlc.res` exceed 32-bit signed `off_t`) use
  64-bit `sceIoLseek` file descriptors on Vita and 64-bit stdio on host,
  fixing `Cannot parse article_nodbg.kst` in Link Support Devices and
  `Cannot read default_dlc.res from god_menu.res` during build.
- Copies the rebuilt `mission.kst` into every preloaded/lookup copy:
  `default_db.res` (Base and the Title archive's `default_db.res`
  reference), `god_g998_Result.res`, `god_m001_Title.res` (its
  `PreLoadTr2_Tbl` points at the Title's inline KST slot), `god_g001_Demo.res`
  and `god_gx000_mission_viewer.res`. Each locale's compressed KST blob is
  appended as a dedicated `patch.rdp` block and the preloaded entries point
  to it with selector `6`; master-linked patch envelopes must not receive
  appended inline selector-C data because those offsets resolve through the
  original package master (which caused a blockzip decompression loop in
  `god_m001_Title`). Keeping these copies in sync prevents the game from
  falling back to a previously loaded mission or reporting
  `unable to load mission.kst`.
- Opening the BGM editor now ensures the installed resource chain and
  `mission.kst` are loaded first, so BGM preview/edit works on a cold editor
  start without running a build beforehand.
- Rebuilds localized `mission.kst`, `en_base.tr2` (plus display names),
  class tables, roster/model/Smi imports, model route/patrol adaptation,
  `quest_flow.tr2` added rows/prerequisite arrays/deletions/remaps, `FieldBgm_tbl`, `source_code_text.tr2`
  category labels, Link Support Device `lsd.tr2`/`article_nodbg.kst`/
  `lsd_str.tr2`, the Result module's copied `mission.kst`, and the parent
  chain (`default_db.res -> god_g999_Base.res -> god_game.res ->
  god_menu.res -> system_update.res`) into
  `ux0:rePatch/PCSE00789/patch.rdp` and `system_update.res`. It also writes
  mission reward/icon arrays, swaps field assets when a draft changes
  `FieldID_tbl`, and discards stale clone rows/module-table entries left by a
  previous build in the active input tree.
- Every modified `.res` directory updates all three language TOC tables with
  their own entries. Localized TR2 tables are appended/patched per locale,
  shared tables patch all three locale TOCs, and inline selectors are written
  explicitly as selector C (never inheriting an external selector). Rebuilding
  a module directory (`module_add_group2_entries`) relocates every inline
  group-5/6 payload that lived inside the old directory region
  (`Parameter_tbl`, `FieldBgm_tbl`, `EventScript_tbl`, `ScriptTr2Field_str`,
  `Table_Musen_*`, and the other per-locale tables) instead of leaving stale
  offsets behind. Directory entries with zero name parts keep `names_ptr=0`;
  in particular the group-2 placeholder slot 0 stays byte-identical to the
  stock module so the game's loader marks it unused instead of attempting to
  read locator 0 at mission start (the build 00.14 start-of-mission assert).
  Field-asset swaps also rename multi-component labels correctly
  (`Field_239.ixo` -> `Field_226.ixo` via `rb_res_rename_label`), reparse the
  module after every payload append (avoiding stale directory pointers after
  realloc), copy the destination field's `FieldBgm_tbl` default, and retire
  old model/Smi slots no longer in the `EnemyList_tbl`/`Smi_tbl` roster so
  the game does not load a donor-field model against the new field. Combined
  with the field template asset swap this fixes the follow-up field-54 crash
  (`resGetInstUrid URID(Label)=0xffffffff` / `mlInfoInit` invalid face).
  After every module edit the Pres directory is repacked so inline group-5/6
  payloads remain inside each locale's directory-table region (the engine
  loader copies only that region into memory); group-2 local bodies remain
  after `data_start` with adjusted file offsets. This fixes the build-00.16
  mission-start crash where `DbList_tbl` resolved outside the loaded
  directory buffer to stale heap bytes.
- Custom clones use isolated donor-copied modules named
  `<XXXX>_<field>_CustomNN` where `<XXXX>` is the four-digit suffix of the
  free-mission donor ID (for example donor 21290 -> `1290_Spiral_tree_39_Custom01.res`,
  donor 562 -> `562_Park_Custom01.res`; story twins resolve through their
  free twin such as 31298 -> 21298 -> `1298_EDEN_after_Custom01.res`),
  linked through free `god_game.res` group-0 slots and new
  `MissionModuleID_tbl` entries. `MissionModuleID_tbl` is extended inside each
  stored locale table's directory region (the directory is rebuilt with the
  new words, shifted group/TOC/name pointers and updated header descriptors),
  so clone rows resolve the new module index in all three locales. Moderately
  master-linked module slots (such as `561_Training_friar_NormalRank01.res`)
  are detached from their package master before editing. The donor identifier
  is rewritten in place in the module directory and embedded TR2 labels.
  Clone modules also get `Version_str = "4\0"`, `Parameter_tbl[0]`
  synchronized to the edit timer and `EventScript_tbl = 0xffffffff`; clone
  KST rows clear donor prerequisite, event-flag and continuation fields, and
  `mission_dlc_ext.tr2` receives a fresh version 4/type 7 row with
  `default_dlc.res` relinked through `god_menu.res`.
- The editor log records each clone creation/remap, loaded draft summaries,
  story-string sanitization, build start/draft list, clone donor/module
  plan, rebuilt KST blocks, preloaded copy targets, custom module builds,
  `mission_dlc_ext.tr2` updates, module-table growth and success/failure.
- Map preview UVs now use exact 384x96 tile pixel fractions on the
  2048x1024 `Base_Mission_Wallpaper.gxt` atlas (one banner per mission,
  mapped with the decompiled `get_mission_graph_index` switch).
- Expected enemy icon slots come from mission KST row `+0xf8` (count) and
  `+0xf9..+0xfd` (Aragami card frames), displayed with the real `icons.vdb`
  atlas.
- Stale custom clone rows (type 2 / variant 4 / category 7, IDs 30000+) found
  in a previously patched input tree are excluded from the generated catalog
  and enemy DB, and defensively hidden by the editor browser, so old debug
  clones such as `30000` no longer appear as stock missions.
- Build worker GL race fixed: load-progress overlay callbacks are suppressed
  off the main UI thread and disabled during building, preventing concurrent
  SceGxm frame submissions (the `Cause 0x00030004` crash dump during Build).
- v00.04 and earlier crash fixes remain: heap-allocated encounter/enemy
  parsers, 1 MiB main-thread stack, safe `copy_stream`, correct clone donor
  lookup, and Result module KST synchronization.

### Executable patch output

`make patches` writes a guarded, FSELF-wrapped `missionorder.self` using the
supplied FAGDec `self_auth.bin` authority (`0x210000101cca0315`) to
`GEB_TOOLS/GE2RBMission/patches/PCSE00789/01.01/`. It guards Mission Order's
empty-category asserts so the `Custom Missions` category works even when
empty. Deploy `fself/bin/missionorder.self` to
`ux0:rePatch/PCSE00789/bin/missionorder.self` and `fself/self_auth.bin` to
`ux0:rePatch/PCSE00789/self_auth.bin` (the editor installs bundled copies
automatically after a successful Build). PCSE00789 reads Survival
continuation chains from `mission.kst` row fields (`+0x102` list, `+0x110`
count, `+0x112` flag) in EBOOT, so no EBOOT survival patch is required.

## Build from this workspace

```bash
make data INPUT_ROOT=/storage/emulated/0/Vita3K/ux0/app/PCSE00789
make vita
make patches
```

(`make` runs `vita` and `patches`.) Output is written to
`/storage/emulated/0/GEB_TOOLS/GE2RBMission/`:
`GE2RBMission-00.25.vpk`, `data/*` (including `icons.vdb`, `missionorder.self` and
`self_auth.bin`), `patches/PCSE00789/01.01/*`, and this README.

## Notes and limitations

- `catalog.vcat` format 03 contains all 955 missions × 3 locales including
  `mission.kst` row `+0xf0` category/rank used by the Mission Order screens
  and survival chain fields at `+0x102`/`+0x110`/`+0x112`. Project format 09
  stores compressed player-count, entry-point and other draft data; formats
  02–08 migrate automatically. The KST writer interns byte-identical
  length-prefixed variable blocks within each locale, reducing duplicate
  mission strings and support rosters without altering their contents.
- Clones use isolated donor copies with identifiers
  `<XXXX>_<field>_CustomNN` (four-digit free-mission donor suffix); up to the unused `god_game.res` module slots
  can be assigned in one project, subject to each slot's name-buffer capacity
  (longest stock slot names hold 34 characters).
- Enemy replacement/addition imports the donor class tables plus its model
  archive and `state_meta_info.emi`; cross-field models have their route and
  patrol/feeding payloads adapted to destination field assets. If the donor
  profile names a route (`Boss.fpth`, `WaniAngry.fpth`, etc.) that the target
  field does not ship, the builder substitutes any usable `.fpth` the field
  does provide and falls back to any cached `.stbl` patrol/feeding list, so
  imported enemies are accepted by fields with a different route/profile
  layout.
- Link Support Device custom rows are appended with IDs above the stock 202
  `lsd.tr2` rows and use free stock article IDs below the current KST maximum;
  device descriptions use a fixed "Custom Link Support Device." string.
- Expected enemy icons use the 97 `AvatarCard_Aragami.gxt` cards; frame 96
  is the stock UNKNOWN placeholder and should be replaced with a real Aragami
  card for custom missions.
- Clone rows clear donor continuation fields rather than inheriting them;
  survival chains are created/linked from a root mission and linked phases can
  be edited directly with **R** without clearing the chain.
- Physical Vita gameplay of compiled rePatch output remains unverified; host
  validation of the 3-locale KST/TR2/custom-module repack, cross-module class
  replacement/addition/deletion, field route adaptation, spawn addition/deletion/remap and spawn-rule validation,
  BGM `FieldBgm_tbl` replacement, Link Support Device stock/custom resources,
  KST solo/4-player roster switching, group-6 `StartVolumeName_str` entry editing
  and Result KST sync is in `tests/host_validate.py` plus
  `tests/host_rb_test.c`, and read-only format tests are in
  `tests/test_ge2rb_formats.py`.
