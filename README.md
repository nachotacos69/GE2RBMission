# GOD EATER 2 RAGE BURST Mission Editor (PCSE00789 01.01, PS Vita)

Build `00.02` is a standalone PS Vita homebrew editor for the North American
**GOD EATER 2 RAGE BURST** release (`PCSE00789`, APP_VER `01.01`). It uses the
GE2 Mission Editor Vita UI foundation (`vitaGL`, PVF fonts, PSP grid keyboard,
persistent logs, staged rePatch output) with a new PCSE00789 backend.

## Using the build

Install `GE2RBMission-00.02.vpk` and copy the files from `data/` to
`ux0:data/GE2RBMission/` (the same folder stores logs, `project.bin` and future
backups):

```text
data/catalog.vcat   -> ux0:data/GE2RBMission/catalog.vcat
data/maps.vmap      -> ux0:data/GE2RBMission/maps.vmap
data/resources.vdb  -> ux0:data/GE2RBMission/resources.vdb
data/enemies.vdb    -> ux0:data/GE2RBMission/enemies.vdb
data/controls.vbtn  -> ux0:data/GE2RBMission/controls.vbtn
```

Enable **Unsafe Homebrew** in HENkaku settings. The editor reads the installed
base and update decrypted through the VitaShell `sceAppMgrGameDataMount`
approach (base `ux0:app/PCSE00789`, update `ux0:patch/PCSE00789`). Both trees
are read-only; output is published under `ux0:rePatch/PCSE00789/`.

On Vita3K / a combined decrypted tree, the editor falls back to
`ux0:app/PCSE00789` read-only, and external audio paths use `data_*` there.

## Controls and features

- Browser: D-pad or left stick selects, **L/R** switches All / Base /
  Expansion / Custom tabs, **Left/Right** filters rank (ALL, 1..15),
  **Cross** opens the mission editor, **Triangle** creates a clone with a free
  congruent ID, **Square** opens the 3-language briefing, **Start** builds all
  saved drafts, **Circle** exits.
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
- Build: rebuilds the three localized `mission.kst` tables and localized
  `en_base.tr2` copies, appends them to the relevant Pres envelopes with
  updated directory entries, and repacks the parent chain
  (`default_db.res -> god_g999_Base.res -> god_game.res -> god_menu.res ->
  system_update.res`) into `ux0:rePatch/PCSE00789/patch.rdp` and
  `system_update.res`. All directory changes are applied to all stored locale
  tables atomically; staged files are verified before publication.

## Build from this workspace

```bash
make data INPUT_ROOT=/storage/emulated/0/Vita3K/ux0/app/PCSE00789
make vita
```

Output is written to `/storage/emulated/0/GEB_TOOLS/GE2RBMission/`:
`GE2RBMission-00.02.vpk`, `data/*`, and this README.

## Notes and limitations

- `catalog.vcat` contains all 955 missions × 3 locales from `mission.kst`.
- Clones use a free mission ID congruent to `donor % 10000`, so the game
  resolves the donor module (`mission_id % 10000`) and the KST bitmap stays
  within its original ID range. Clones reuse the donor's mission module.
- Enemy icon IDs are displayed as slots; the dedicated enemy icon texture atlas
  was not located in the current PCSE00789 resource set.
- Physical Vita gameplay of compiled rePatch output is unverified; host
  validation of the 3-locale KST/TR2 repack and chain is in
  `tests/test_ge2rb_formats.py` plus the host repack test.
