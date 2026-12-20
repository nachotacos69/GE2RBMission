# GOD EATER 2 RAGE BURST Mission Editor (PCSE00789 01.01, PS Vita)

Build `00.04` is a standalone PS Vita homebrew editor for the North American
**GOD EATER 2 RAGE BURST** release (`PCSE00789`, APP_VER `01.01`). It uses the
GE2 Mission Editor Vita UI foundation (`vitaGL`, PVF fonts, PSP grid keyboard,
persistent logs, staged rePatch output) with a new PCSE00789 backend.

## Using the build

Install `GE2RBMission-00.04.vpk` and copy the files from `data/` to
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

- Browser: D-pad or left stick selects, **L/R** switches All / Base /
  Expansion / Custom tabs, **Left/Right** filters rank (ALL, 1..15),
  **Cross** opens the mission editor, **Triangle** creates a custom clone,
  **Square** opens the 3-language briefing, **Select** (or Start) builds all
  saved drafts, **Circle** exits.
- v00.04 fixes the crash when opening enemies/spawns/build (the 207 KiB
  encounter and 49 KiB enemy parser structs were stack-allocated on Vita's
  small main stack; they are now heap-allocated and the main thread stack is
  raised to 1 MiB), fixes uninitialized encounter cleanup, fixes clone drafts
  resolving the donor module when opening enemies/spawns, fixes rank display
  and filtering being off by one, and fixes the browser button mapping
  (Triangle = clone, Select/Start = build). Build also updates the Result
  module's copied `mission.kst` lookup tables alongside `default_db.res`.
- Map previews use all 30 linear 384x96 wallpapers from
  `Base_Mission_Wallpaper.gxt`, mapped to fields with the decompiled
  `get_mission_graph_index` switch.
- Expected enemy icon slots come from mission KST row `+0x11c`.
- Every mission text field (title, briefing, field name, objective, context)
  opens **three language bars** (`Lang 1:`, `Lang 2:`, `Lang 3:`) matching the
  three stored PCSE00789 locale tables. Cross edits the selected language with
  the grid keyboard; L/R scrolls long briefings.
- Mission editor: time, rank, field ID, 3-language strings, enemies, spawns
  and BGM preview. Start saves the draft to `ux0:data/GE2RBMission/project.bin`.
- v00.02 fixes the startup sceGxm crash by initializing vitaGL with
  `vglInitExtended(...)`, waiting for vblank and setting analog controller
  sampling before any GL/UI call; the map atlas is power-of-two 2048x1024.
- Enemy database (`enemies.vdb`): 2,518 donor enemy classes collected from 722
  PCSE00789 mission modules, browsable from the editor (Enemy database row or
  Triangle in the enemy roster) with behavior, model, HP and family IDs.
- Enemies detail editor: localized display names (3 bars), four-player HP,
  entry limit, family and genus IDs. Numeric edits become TR2 overrides applied
  to every localized `en_base` copy during build.
- Spawns / encounter editor (`quest_flow.tr2`): browse all quest rows, inspect
  all 20 columns, edit scalar fields (conditions, timers, class ID, count,
  delay, goal/flags, state) and choose spawn volumes from the module's
  `geometry_volume.gmvl`. The compiler applies overrides to all affected TR2
  tables and repacks the module archive with the 3-locale directory updates.
- Enemies: reads the mission module's localized `en_base.tr2` copies for all
  three locales and edits `en_base_display_name` (the localized enemy name
  below the ASCII name) via the same 3-bar editor.
- BGM preview: catalog of 307 external `nus3bank`/`.at9` tracks from
  `GameBgm_tbl` and 49 `mission_bgm.tr2` sets. The runtime locates the
  embedded RIFF/AT9 payload inside the external `data_X/*.nus3bank` file and
  decodes/plays it through `sceAtrac` + `sceAudioOut`.
- Build: rebuilds the three localized `mission.kst` tables, localized
  `en_base.tr2` copies, `source_code_text.tr2` category labels, and the
  parent chain (`default_db.res -> god_g999_Base.res -> god_game.res ->
  god_menu.res -> system_update.res`) into `ux0:rePatch/PCSE00789/patch.rdp`
  and `system_update.res`. All directory changes are applied to all stored
  locale tables atomically; staged files are verified before publication.
- **Custom clone modules (v00.03):** clones no longer reuse or mutate the
  donor mission module. Each clone gets its own module archive and identifier
  `<ID>_<FIELD>_Custom<NN>` in generation order (for example
  `562_Park_Custom01.res`), with internal TR2 labels rewritten to
  `data-GameData-mission-562_Park_Custom01-db-enemy-Tr2-en_base.tr2` etc.
  The module archive is copied from the donor, preserving all field assets
  (`NPC.fpth`, `npc_ai_seq.nas`, `col.ml`, `geometry_volume.gmvl`, `.stbl` and
  others), and is linked through a free `god_game.res` group-0 slot +
  appended `MissionModuleID_tbl` entry. Clone KST rows store the real
  `+0xe0` module-table index. Stock mission edits still update their shared
  module slot as before.
- **Mission Order / custom category:** mission modules and KST rows are now
  resolved through `mission.kst` row `+0xe0` -> `MissionModuleID_tbl` ->
  `god_game.res` group-0 slot. Clone IDs are allocated in `30000..31298`
  (Mission Order ignores `10000..19999`); old `10xxx` clone drafts are
  migrated on load. Clone rows use mission type `2` ("Extras") and unused
  category `7` (label index 6, `source_code_text` row 1096, "Category 6"),
  which the compiler rewrites to **Custom Missions** in all 3 locales.
- **Executable patch output:** `make patches` writes a guarded, FSELF-wrapped
  `missionorder.self` using the supplied FAGDec `self_auth.bin` authority
  (`0x210000101cca0315`) to
  `GEB_TOOLS/GE2RBMission/patches/PCSE00789/01.01/`. It only guards Mission
  Order's empty-category asserts so the same `Custom Missions` category works
  even when empty. Deploy `fself/bin/missionorder.self` to
  `ux0:rePatch/PCSE00789/bin/missionorder.self` and `fself/self_auth.bin` to
  `ux0:rePatch/PCSE00789/self_auth.bin`. PCSE00789 reads Survival continuation
  chains from `mission.kst` row fields (`+0x102` list, `+0x110` count,
  `+0x112` flag) in EBOOT, so no EBOOT survival patch is needed.

## Build from this workspace

```bash
make data INPUT_ROOT=/storage/emulated/0/Vita3K/ux0/app/PCSE00789
make vita
make patches
```

(`make` runs `vita` and `patches`.) Output is written to
`/storage/emulated/0/GEB_TOOLS/GE2RBMission/`:
`GE2RBMission-00.04.vpk`, `data/*` (including `missionorder.self` and
`self_auth.bin`), `patches/PCSE00789/01.01/*`, and this README.

## Notes and limitations

- `catalog.vcat` contains all 955 missions × 3 locales from `mission.kst`.
- Clones use isolated donor copies with identifiers `<ID>_<FIELD>_CustomNN`;
  up to the 13 unused `god_game.res` module slots can be assigned in one
  project, subject to each slot's name-buffer capacity (longest stock slot
  names hold 34 characters).
- Enemy icon IDs are displayed as slots; the dedicated enemy icon texture atlas
  was not located in the current PCSE00789 resource set.
- Cross-module enemy replacement and Survival chain editing are not yet
  exposed in the UI; custom clone rows preserve donor field resources and
  continuation fields.
- Physical Vita gameplay of compiled rePatch output is unverified; host
  validation of the 3-locale KST/TR2/custom-module repack and chain is in
  `tests/host_validate.py` plus `tests/host_rb_test.c`, and read-only format
  tests are in `tests/test_ge2rb_formats.py`.
