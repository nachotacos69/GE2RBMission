# GOD EATER 2 RAGE BURST Mission Editor (PCSE00789 01.01, PS Vita)

Build `00.05` is a standalone PS Vita homebrew editor for the North American
**GOD EATER 2 RAGE BURST** release (`PCSE00789`, APP_VER `01.01`). It uses the
GE2 Mission Editor Vita UI foundation (`vitaGL`, PVF fonts, PSP grid keyboard,
persistent logs, staged rePatch output) with a new PCSE00789 backend.

## Using the build

Install `GE2RBMission-00.05.vpk` and copy the files from `data/` to
`ux0:data/GE2RBMission/` (the same folder stores logs, `project.bin` and future
backups):

```text
data/catalog.vcat          -> ux0:data/GE2RBMission/catalog.vcat
data/maps.vmap             -> ux0:data/GE2RBMission/maps.vmap
data/resources.vdb         -> ux0:data/GE2RBMission/resources.vdb
data/enemies.vdb           -> ux0:data/GE2RBMission/enemies.vdb
data/controls.vbtn         -> ux0:data/GE2RBMission/controls.vbtn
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

### Mission Order browser (v00.05)

The browser follows the in-game Mission Order hierarchy:

1. **Mission Order screen** — choose one of seven orders:
   **Standard Mission** (difficulty ranks 1–15), **Hard Mission** (1–15),
   **Extras** (special rank names, including **Custom Missions**),
   **Special** (difficulty ranks; empty/RNG-locked ranks are grayed out),
   **GE2RB Missions** (special DLC pack ranks), **Special Missions**
   (Survival/special ranks), and **Custom** (all visible draft clones).
2. **Select Rank screen** — Up/Down selects a rank; Cross lists its missions.
   All ranks are shown so missing/empty ranks remain visible and dimmed.
3. **Mission list** — Up/Down selects a mission; the right panel shows exactly
   one properly cropped 384x96 map banner, localized title/field/objective,
   briefing preview and expected enemy icon slots.
   **Cross** opens the editor, **Triangle** creates a custom clone (or deletes
   the selected clone draft), **Square** opens the 3-language briefing,
   **Select/Start** builds all saved drafts, **Circle** goes back.

Clone rows are type 2/category 7 (`Custom Missions`) so the same clones appear
under **Extras > Custom Missions** in-game and under **Custom** in the editor.

### Mission editor

- Edits title, briefing, field name, objective and context in **three stored
  language bars** (`Lang 1:`, `Lang 2:`, `Lang 3:`) matching the three
  PCSE00789 locale tables. Cross edits with the grid keyboard; L/R scrolls.
- Time, rank/difficulty and field ID are adjustable with Left/Right. Changing
  rank on a normal mission also updates its Mission Order category (`+0xf0`);
  hidden continuation categories (241–254) are preserved.
- **Enemies**: roster list with HP/limit/status. **Cross** edits stats and
  localized display names (3 bars); **Square** opens the donor enemy database
  and replaces the class (all class TR2 tables plus donor model and
  `state_meta_info.emi` are imported and remapped to the target class slot);
  **Triangle** deletes the class together with every `quest_flow` spawn row
  that uses it, remapping the remaining class IDs and wave references;
  **L trigger** restores the original class. Duplicate behavior names in the
  final roster are rejected at build time.
- **Spawns (`quest_flow.tr2`)**: browse rows, **Cross** edits fields and spawn
  volumes from `geometry_volume.gmvl`; **Triangle** deletes the selected
  spawn row (later prerequisite references to it are cleared); **Square**
  restores explicitly deleted spawn rows. Deleted rows and remapped class IDs
  are shown in the live preview.
- **BGM**: five `FieldBgm_tbl` track slots are shown per mission; Left/Right
  steps the track ID, **Cross** opens the 307-track `GameBgm_tbl` picker,
  **Triangle** previews via `sceAtrac`, and the chosen IDs are written back
  into the mission module group-5 `FieldBgm_tbl` on build.
- Mission editor **Start** saves the draft to
  `ux0:data/GE2RBMission/project.bin` format 03 (older format 02 projects are
  migrated automatically on load).

### Build and repack

- Build runs in a worker thread with a live progress screen showing the
  current phase, percentage, elapsed/estimated time and a **Circle cancel**
  action. Cancellation or failure removes staged files and preserves the
  previous rePatch output; publication happens only after verification, then
  a result screen reports success/failure, draft count and elapsed time.
- Rebuilds localized `mission.kst`, `en_base.tr2` (plus display names),
  class tables, roster/model/Smi imports, `quest_flow.tr2` deletions/remaps,
  `FieldBgm_tbl`, `source_code_text.tr2` category labels, the Result module's
  copied `mission.kst`, and the parent chain (`default_db.res ->
  god_g999_Base.res -> god_game.res -> god_menu.res -> system_update.res`)
  into `ux0:rePatch/PCSE00789/patch.rdp` and `system_update.res`.
- Custom clones still use isolated donor-copied modules named
  `<ID>_<FIELD>_CustomNN`, linked through free `god_game.res` group-0 slots
  and appended `MissionModuleID_tbl` entries.
- Map preview UVs now use exact 384x96 tile pixel fractions on the
  2048x1024 `Base_Mission_Wallpaper.gxt` atlas (one banner per mission,
  mapped with the decompiled `get_mission_graph_index` switch).
- Expected enemy icon slots come from mission KST row `+0x11c`.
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
`GE2RBMission-00.05.vpk`, `data/*` (including `missionorder.self` and
`self_auth.bin`), `patches/PCSE00789/01.01/*`, and this README.

## Notes and limitations

- `catalog.vcat` format 02 contains all 955 missions × 3 locales including
  `mission.kst` row `+0xf0` category/rank used by the Mission Order screens.
- Clones use isolated donor copies with identifiers `<ID>_<FIELD>_CustomNN`;
  up to the 13 unused `god_game.res` module slots can be assigned in one
  project, subject to each slot's name-buffer capacity (longest stock slot
  names hold 34 characters).
- Enemy replacement imports the donor class tables plus its model archive and
  `state_meta_info.emi`; donor model route/point resources are preserved as
  embedded in the model archive.
- Enemy icon IDs are displayed as slots; the dedicated enemy icon texture atlas
  was not located in the current PCSE00789 resource set.
- Survival continuation chain editing is not exposed; clone rows preserve
  donor continuation fields.
- Physical Vita gameplay of compiled rePatch output remains unverified; host
  validation of the 3-locale KST/TR2/custom-module repack, cross-module class
  replacement/deletion, spawn deletion/remap, BGM `FieldBgm_tbl` replacement
  and Result KST sync is in `tests/host_validate.py` plus
  `tests/host_rb_test.c`, and read-only format tests are in
  `tests/test_ge2rb_formats.py`.
