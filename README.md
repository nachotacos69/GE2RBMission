# GOD EATER 2 RAGE BURST Mission Cloner/Editor

A standalone PS Vita homebrew editor for **PCSE00789, APP_VER 01.01**
(North America), with English, French and Spanish mission data.

**Latest released build: 00.25.** This checkout builds the **00.26 test candidate**
with menu and safety fixes. See [changelog.md](changelog.md) for release history.

> **00.26 menu change:** **Custom Missions** is a seventh top-level entry below
> **Special Missions**, opening the custom list directly. It is disabled when
> no custom missions exist. Extras no longer exposes the empty Defense Unit row
> caused by the old custom-category placement. Patched-instruction tests pass;
> the user reports the refreshed candidate working, and the latest editor log
> confirms successful resource rebuilding and executable installation.

## Sample previews

User-supplied gameplay examples from December 22–29, 2026. These show in-game
encounters, not the editor UI; some captures predate 00.26.

| Gameplay sample 1 | Gameplay sample 2 |
| --- | --- |
| ![Player facing two Aragami in a ruined arena](docs/images/gameplay-01.png) | ![Player facing Aragami inside a dark structure](docs/images/gameplay-02.png) |
| **Gameplay sample 3** | **Gameplay sample 4** |
| ![Aragami encounter beside a broken platform](docs/images/gameplay-03.png) | ![Aragami encounter in a red-lit field](docs/images/gameplay-04.png) |

## 1. Requirements and installation

1. Install the North American game and update **01.01**. Other title IDs and
   versions are not supported by the supplied layouts or executable guards.
2. Enable **Unsafe Homebrew** in HENkaku settings. Configure a compatible
   rePatch setup and back up your save data and existing overrides.
3. Install `GE2RBMission-00.26.vpk` for this test candidate (`00.25` is the last
   released build). Keep its matching VPK and generated data together.
4. Copy the package's `data/` contents to `ux0:data/GE2RBMission/`:

   | Package file | Purpose |
   | --- | --- |
   | `catalog.vcat` | Mission hierarchy, localized text and stock metadata |
   | `maps.vmap` | Mission map banners |
   | `resources.vdb` | BGM tracks, song sets and loop metadata |
   | `enemies.vdb` | Donor enemy database |
   | `controls.vbtn` | Controller button textures |
   | `icons.vdb` | 97 expected-Aragami cards |
   | `missionorder.self` | Version-guarded Mission Order override |
   | `self_auth.bin` | Matching executable authority data |

5. Launch the editor. If data is missing or mounting fails, fix that error
   before building. Preserve logs when reporting a problem.

The editor reads installed game data **without modifying it**:

| Environment | Read-only source |
| --- | --- |
| Physical Vita | Decrypted base/update mount using `sceAppMgrGameDataMount`; base `ux0:app/PCSE00789`, update `ux0:patch/PCSE00789` |
| Vita3K / combined decrypted tree | Fallback `ux0:app/PCSE00789`; external audio uses its `data_*` files |

## 2. First mission workflow

1. Choose **Mission Order → Rank → Mission**. Use **L/R shoulders** to filter
   **ALL / FREE / STORY**; stock lists follow the game's KST order field.
2. Press **Triangle** to create a custom clone, or **Cross** to edit a mission.
   A story donor uses its free-mission twin where available.
3. Change the desired fields. Press **Start inside the mission editor** to
   **save the draft**. Saving is not the same as building.
4. Return to a browser screen. Press **Select or Start** to **build all saved
   drafts**, not unsaved work currently open in an editor.
5. Read the result screen and log. On success, restart the game to load the
   generated rePatch output, then test the mission.

In this checkout, deleting a draft updates the project only; **Build again**
to update deployed missions. With no drafts remaining, Build offers to restore
the stock resource pair. It does not delete unrelated rePatch files or reset
executable overrides.

## 3. Controls

**Left/Right** means the D-pad; **L/R** means shoulder buttons. Screen footers
show context-specific actions. Hold Up/Down to scroll repeatedly.

| Screen | Controls |
| --- | --- |
| Mission orders / ranks | Up/Down select; Cross open; L/R variant filter; Select/Start build; Circle back/exit |
| Mission list | Cross edit; Triangle clone stock mission / delete selected custom draft; Square briefing; L/R filter; Select/Start build |
| Mission editor | Up/Down field; Left/Right adjust numeric choices; Cross open subeditor; **Start save draft**; Circle back with discard confirmation |
| Enemy roster | Cross inspect/edit; Square replace from database; Select add donor class; Triangle delete; R restore deleted classes; Left/Right page; Start all encounter tables |
| Spawn list | Cross rules; Select add row; Triangle delete row; Square restore deleted stock rows; R quest-flow guide |
| Spawn rule editor | Cross edit selected field; Triangle delete row; use the right-side guide for dependencies |
| Survival chain | Select add phase; Cross replace; Triangle remove; Square link/finish; Start clear chain; R edit selected phase |
| Mission BGM | Left/Right track; Cross picker; Triangle preview |
| Briefing / guides | Up/Down scroll; Circle back |
| Build progress | Circle requests cancellation while the screen permits it |
| Build result | Cross/Circle return |

### Text keyboard

The US QWERTY keyboard supports D-pad/Cross and front-touch input, Symbols,
Shift/Caps, Space, New line, Clear, Keep and Cancel. Hold Circle or touch
Delete for accelerated deletion. Text editors expose the three stored locale
bars; do not assume changing one language updates another.

## 4. Editing reference

| Feature | What is editable / important limits |
| --- | --- |
| Mission text | Title, briefing, field name, objective and context in three locales |
| Basic settings | Timer, rank/difficulty and field ID; field changes import destination field resources and adapt enemy routes |
| Player count | Solo empties the support-NPC roster; 4-player/NPC retains a populated stock roster or supplies the standard 45-pair roster. Edit the field-name text separately if it still says “Solo Mission.” |
| Entry points | Eight `StartVolumeName_str` geometry names: NPC slots 1–4, player slots 5–8. Names must exist in the destination field, e.g. `FIX_Event_Entry_0001`. |
| Enemies | Original/replaced/added classes, localized names, class-scoped TR2 stats and arrays; up to 12 classes. Deletion compacts class IDs and updates spawn references. |
| Spawns | Conditions, timers, counts, geometry volumes and up to six prerequisite row/state pairs. Inactive fields are disabled; validation checks class limits, reserve pools and remaining goal/spawn rows. |
| Rewards | 32 article-ID slots with weight, quantity and extra fields; article-name picker and manual/sentinel IDs |
| Expected Aragami | Up to five cards; frames 0–96, where 96 is the stock UNKNOWN placeholder. These are not the support-NPC roster. |
| Link Support Devices | Two slots, stock devices or custom attack/effect values; up to three effects per custom device |
| Survival | Root plus up to seven continuation phases. Already-reserved phases cannot be linked to another chain. R edits a linked phase without unlinking it. |
| BGM | Five module track slots; picker has 307 tracks and marks looped entries |

### Example: Q1 defeated → Q2 appears

1. Set Q1 **Goal = 1**, **End mode = 4** (defeat spawned enemies).
2. Set Q2 **Start mode = 4** (prerequisites), with **Q1 state = 4** (Complete).
3. Set Q2's class, count, volume and End mode. Entry delay values `1..6`
   mean `0/30/60/120/180/300` seconds after it starts.
4. For Q3 after Q1, also require Q1 state 4. For Q3 after Q2, require Q2
   state 4 instead. State 3 (Climax) is **not** completion.
5. Save the draft, build, and test. An empty preview is allowed while editing;
   it does not imply a mission with no valid goal/spawn will build.

## 5. Saved files, output and recovery

| Path | Contents |
| --- | --- |
| `ux0:data/GE2RBMission/project.bin` | Saved drafts; compressed `GE2RBD09` format |
| `project.bin.prev` in the same folder | Previous primary saved through normal rotation |
| `project.bin.first` in the same folder | First preserved pre-replacement file; not necessarily the newest draft |
| `ux0:data/GE2RBMission/` logs | Startup, recovery, draft and build diagnostics |
| `ux0:rePatch/PCSE00789/patch.rdp` | Generated resource archive |
| `ux0:rePatch/PCSE00789/system_update.res` | Matching generated root resource |
| `ux0:rePatch/PCSE00789/bin/missionorder.self` | Bundled module installed after a successful nonempty build |

- Formats **02–08 migrate on load**. Format 09 compresses the version-08 record
  layout; it is not a portable interchange format. Older editors cannot read it.
- Back up the whole project set before downgrading. Keep the originals if
  manually recovering a damaged project.
- This checkout rejects incomplete legacy projects and tries `.prev`, then
  `.first`. Failed initialization/recovery does not authorize replacing them.
- Changed saves are staged and read back; unchanged saves skip writes. Failed
  draft save/delete operations are rolled back in memory.
- Resource publication rolls back operations it actually performed. If storage
  also prevents rollback, the log identifies retained `.prev` files; inspect
  these before retrying. The two-file publication is **not power-loss atomic**.
- Executable/authority files are individually staged and verified, but they
  are **not in the same transaction** as the resource pair. An executable-copy
  failure is reported even if resources were already built.

## 6. Known limits and troubleshooting

| Symptom / limit | Action / explanation |
| --- | --- |
| Missing catalog or atlases | Recopy matching package data; do not replace your project with package files |
| Cannot mount installed game | Check title/update, Unsafe Homebrew and base/update `work.bin`; retain the editor log |
| Draft saved but game unchanged | Build saved drafts and restart the game; verify rePatch configuration |
| Build/copy failure | Read the result and log; check free space and any `.prev` files before retrying |
| `Clone ID ... already exists` when rebuilding a custom Survival chain | Install the refreshed 00.26 candidate VPK and Build the same saved drafts again. The rebuild cleanup now recognizes hidden custom phases. Do not delete your project or change its mission IDs. Genuine stock/duplicate-ID collisions are still rejected. |
| Game crashes loading lists after the interim safety build | Replace the editor-data `missionorder.self` with the corrected distribution copy, Build again, and restart the game. The interim wide hook overlapped a loader relocation; see [patch notes](research/PSVITA/PATCHES.md). Keep your project. |
| Custom Missions / empty Defense Unit still inside Extras | You are using the old menu override. Update the editor and matching `data/missionorder.self`, Build saved drafts again, and restart the game. Keep your project. A genuinely populated stock Defense Unit category is not hidden. |
| Custom module capacity | The compiler reuses 13 stock unreferenced module slots, also constrained by slot-name capacity; the 64-draft project limit is not a promise of 64 simultaneous clones |
| Cross-field imports | Routes/patrol data are adapted from destination assets; host structural validity does not guarantee every enemy/field combination plays correctly |
| Gameplay confidence | Host suites and Vita packaging pass; the user reports the refreshed 00.26 candidate working. A complete physical-Vita test matrix across locales, mission clear/results and storage failures is not recorded. |

## 7. Build and test from source

Requires Python 3, a host C compiler, CMake, LLVM (`clang`, `ld.lld`,
`llvm-objcopy`, `llvm-nm`) and VitaSDK (including the libraries in
`src/PSVITA/CMakeLists.txt`). Game/ELF inputs remain read-only.

```bash
export VITASDK="$HOME/vitasdk"
make INPUT_ROOT=/storage/emulated/0/Vita3K/ux0/app/PCSE00789 \
     FAGDEC_ROOT=/storage/emulated/0/GE2RB/PCSE00789_FAGDEC
```

`make` builds Vita data/VPK plus guarded executable output. Default distribution:
`/storage/emulated/0/GEB_TOOLS/GE2RBMission/`; override with `OUTPUT_DIR=...`.
`make data`, `make vita` and `make patches` are also available individually.

```bash
python3 -B tests/test_project_format.py
python3 -B tests/test_editor_regressions.py
python3 -B tests/test_executable_patches.py
python3 -B tests/test_missionorder_menu.py
python3 -B tests/test_ge2rb_formats.py
python3 -B tests/test_host_backend.py
# Optional: read-only format-09 fixture, including rebuild from generated output
python3 -B tests/test_host_backend.py --project /path/to/project.bin
```

Tests write only disposable fixtures or ignored `build/` output. The executable
test needs the exact local FAGDec module; the backend test needs the installed
decrypted game tree. The menu instruction suite additionally needs the optional
test-only dependency `unicorn==2.1.4`; installation is documented in its header.
Neither downloads game files. Host tests do not substitute for running the
compiled output on Vita.

## AI assistance disclaimer

This is a hand-coded project developed with AI assistance for research, coding,
debugging, testing and documentation. AI is used only as a development
assistant: no AI runs in the editor or mission compiler, and missions are not
generated by AI at runtime.

## Documentation

- [Changelog](changelog.md) — release history and unreleased changes.
- [Research overview](research/PSVITA/README.md) — formats and verified evidence.
- [Executable patch notes](research/PSVITA/PATCHES.md) — guards, menu limitations and references.
- [Current handoff](research/PSVITA/STATUS.md) — work state and next verification.
- [Project instructions](AGENT.md) — scope, read-only inputs and working rules.
