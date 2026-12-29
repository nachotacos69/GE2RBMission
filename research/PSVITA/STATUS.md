# GE2RB Vita — current handoff

Updated **2026-12-29**. Released baseline: **00.25 / `929c999`**.
Current **00.26** menu/safety work is **user-confirmed working**, with source
commit/push requested; no new release tag was requested. Detailed release
history is consolidated in [changelog.md](../../changelog.md); historical
diagnostic notes remain in git history rather than being current instructions.

## Current implementation

| Area | Verified implementation / scope |
| --- | --- |
| Game | PCSE00789 APP_VER 01.01 only; all game/ELF inputs read-only |
| Resources | Active update hierarchy, three locales, master-linked Pres envelopes and inline directory repacking |
| Missions | 955 stock KST rows, stride 312; clone module binding through `MissionModuleID_tbl` |
| Clone IDs | Free range 20000–29999, normally starting 21313; old IDs and survival references migrate |
| Mission settings | Text, timer/rank/field, rewards, Aragami cards, Link Support Devices, solo/party roster, eight entry names |
| Encounters | Class/table overrides, add/replace/delete, destination route adaptation, quest source/view mapping and validation |
| Survival | Root plus seven continuation phases; byte flag at `+0x112`; linked phase editing |
| Projects | Compressed GE2RBD09; complete legacy 02–08 migration; bounded checksum/size validation and backup recovery |
| Menu | Virtual seventh row implemented and ARM-instruction tested; user reports refreshed candidate working. Internal parser remains six types. |

## Unreleased fixes

- Failed publication touches only backed-up/installed targets during rollback;
  failed rollback retains `.prev` and logs its location. Not power-loss atomic.
- Failed save/delete restores the live list. Failed initialization/recovery
  cannot authorize writes; shutdown does not automatically overwrite projects.
- Incomplete legacy projects try backups instead of migrating partial data over
  them. Empty projects can explicitly build a stock resource pair.
- Browser uses `rank_label()`'s returned string for every heading.
- Executable copies are staged/read back and errors surfaced. They remain
  separate from resource-pair publication.
- Rebuild cleanup shares one KST/DLC signature for standalone clones and hidden
  custom Survival phases, preventing false duplicate-ID failures.
- Stock-derived Mission Order edits skip allocation only for count zero;
  positive allocation/null checks and negative-count assertions remain intact.
  **The interim wide hook was broken:** a loader relocation at `0x8101e4ce`
  corrupts its branch bytes. The replacement changes only the short instructions
  at `0x8101e4d2`/`0x8101e4dc`, avoiding every relocation target.

## Follow-up: game crash loading lists

The user's `/storage/emulated/0/GE2RB/logs/` contains `editor.log` and
`project.bin`, but no game crash trace. The editor loaded/saved and built two
clones successfully; their project also passes host three-locale text and
module-binding validation without changing the supplied file.

Loader replay confirms the interim wide hook is corrupted even at the original
load addresses (`00f0bb8016dc0ce0 → 00f0bd80e0cc0ce0`). The new regression
checks all 6,441 relocation writes at three load layouts, rejects the old
overlap, and checks the narrow guard's count paths. This identifies an actual
patch defect, not a game-side PC/backtrace or proof all crashes are eliminated.
See [PATCHES.md](PATCHES.md) for exact records, bytes and reproduction.

The user subsequently confirmed the narrow guard works. The 00.26 candidate
also adds the requested menu route: install the matching VPK and **editor-data**
files, then Build and restart the game. Replacing only the deployed SELF lets
the next Build restore an old bundled copy. Preserve the project.

## Implemented: seventh main-menu row (2026-12-29 follow-up)

The user supplied screenshots
`2026-12-29-185228-272786.png` (Extras rank list showing the empty Defense Unit
row and Custom Missions) and `2026-12-29-185714-358061.png` (six main rows).
Pressing the empty Defense Unit row still crashes. No game exception PC supplied.

New `tools/missionorder_menu.{S,ld,py}` implements virtual UI identity 6 mapped
to existing parser type 2/category 7. Changes cover seven-row allocation/count,
constant UTF-8 label (main_EE61E4DF converts TR2 to UTF-8), enable vector byte 6,
forward/back skipping of the rank submenu, difficulty/array/selected-row
dispatch, count/index/remembered-ID lookup and old selection migration.
Extras scans every category except reserved 7, so an empty 6 no longer appears;
a genuine populated 6 is preserved. Resource compiler no longer relabels 1096.

There is no stock code cave. The builder extends segment 0 from 0x2e85c to
0x2effc within its own unused VA tail, injecting PC-relative code at 0x8102e860.
Only later file offsets shift by 0x7a0; both load VAs and every original
relocation record are retained. Round-up-to-page text allocation is unchanged.
All 19 current instruction edits avoid relocation writes; full byte/layout
reverse check passes. Unicorn 2.1.4 built successfully in ignored
`build/test-deps`. `tests/test_missionorder_menu.py` executes patched instructions
at three relocated layouts: full constructor/selected row/native Cross input,
lookup/fifth argument, enable state, Extras, labels, navigation, migration,
and full list publication for 0/1/2/13/159/160/−1 and positive allocation failure.
Explicit engine/UI stubs are used; it is not game-side execution/rendering.

Keep the live user checklist in chat, not a separate checklist file. Preserve
supplied inputs. The user subsequently authorized source commit/push after
confirming the refreshed candidate works; no tag or direct game deployment was
requested.

User confirmation is recorded below. A complete physical-Vita matrix covering
every locale, no-clone state, launch/clear/results and storage-failure recovery
is not recorded; host success is not a substitute for that matrix.

## Validation commands

```bash
python3 -B tests/test_editor_regressions.py
python3 -B tests/test_project_format.py
python3 -B tests/test_executable_patches.py
python3 -B tests/test_missionorder_menu.py
python3 -B tests/test_ge2rb_formats.py
python3 -B tests/test_host_backend.py
python3 -B tests/test_host_backend.py --project /storage/emulated/0/GE2RB/logs/project.bin
make vita OUTPUT_DIR="$PWD/build/verification-package"
make patches OUTPUT_DIR="$PWD/build/verification-package"
```

Focused tests exercise unchanged production helpers extracted into host
harnesses; they do not emulate the complete Vita UI. The guard test checks
hash/bytes/branch paths and loader writes. The optional Unicorn suite executes
patched menu instructions with stub APIs, not the game. The backend runner
builds seven drafts, rejects invalid edits and validates three-locale output.
All scratch/output stays in disposable fixtures or ignored `build/`.

On 2026-12-29 all six host suites passed after the menu changes, including
Unicorn. Both synthetic seven-draft and supplied two-draft outputs validate
in all locales, with stock labels preserved. The 00.26 VPK builds; FSELF
generation with the segment extension also passes exact-segment verification.
Scratch output: `build/verification-package/`; external test distribution:
`/storage/emulated/0/GEB_TOOLS/GE2RBMission/`. Candidate
`GE2RBMission-00.26.vpk` has verified SFO version `00.26`, title ID `G2RB00001`.
Bundled SELF is **117,303 bytes**, SHA-256
`e60b5ec05b2c95928746fa781007856cb7a39267fed5c3965c07d522f2d3c44f`;
19 guarded edits, 398-byte PC-relative payload, exact reverse check and both
instruction/guard suites against that SELF pass. Packaged relative links pass.
These checks did not create a tagged release or directly deploy into the game.

External candidate refresh completed: 21 files individually staged and read
back; unrelated files and older VPKs preserved, documentation links rechecked.
No project/installed-game files were written. No background jobs are running.

## Fixed: Survival rebuild failure (2026-12-29)

Earlier supplied logs reported `KST build failed: Clone ID 21316 already exists`.
The current read-only format-09 project has four clones: 21313/21314 and the
21315 -> 21316 Survival chain. Its SHA-256 is
`3e08e83ce21830203c85ac0d57966c20b9514146ac9b7ece927a1faf72b45c3d`.
It builds successfully from stock. Reopening that scratch output as
`GAME_DATA_ROOT` reproduces the exact duplicate-ID failure. The classifier only
removes type-2/variant-4/category-7 rows from earlier builds; a linked custom
phase is category **249** (`256 - 7`), Survival flag 1, phase count 0.
Stock category-249 phases are type **3**, not type 2. All 955 stock rows in all
three locales lack either custom signature.

`rb_kst_row_is_custom_clone()` now recognizes both signatures and is shared by
KST and `mission_dlc_ext.tr2` cleanup, replacing the duplicated helpers. Changing
only KST cleanup exposed a second failure (`Cannot rebuild mission_dlc_ext.tr2`)
from the same missed hidden phase; sharing recognition fixes both stages.
Targeted regression tests exercise repeat builds, seven hidden custom phases,
unlink/deletion, all-stock-row preservation and genuine ID collision rejection.
The supplied-project runner now rebuilds using its previous generated output:
both builds pass with byte-identical KST/DLC tables and stable module bindings
across all three locales. All six host suites, including Unicorn instruction
execution and the expanded backend regressions, pass after the fix. The
refreshed **00.26** VPK builds and passes ZIP/SFO/eboot verification: **605,436
bytes**, SHA-256
`bde741ca331548b313771a35ddb77c770d247f1b388f3cac1f95fee8becf84d9`.
The generated game SELF is unchanged (hash above); both guard and Unicorn
suites also pass against the packaged SELF. Packaged documentation links pass.
External candidate refresh completed with staged writes/readback: five changed
files (VPK, README, changelog, research README and this handoff); 16 other
candidate files were identical and left untouched. Older VPKs/unrelated files
are preserved. All 21 candidate paths were verified. Supplied logs/projects and
installed game remain untouched. No tag or direct game deployment was performed.
Keep the live checklist in chat.

## User confirmation and source publication (2026-12-29)

The user now reports **"everything is okay"** and requests local commit and
remote push. The replacement `editor.log` confirms the four-draft rebuild
completed in **17 seconds**, producing a **15,704,432-byte** patch; executable
override installation also reports **OK**. No warnings/errors are logged.
The supplied project retains the SHA-256 recorded above. The log's SHA-256 is
`c875aa9a2dd7d24e67a130d79285e54f5a8168337850768f1573c1367e89049c`.

All six host suites and the supplied-project stock/rebuild validation were
rerun successfully before source publication, including both instruction
suites against the packaged SELF. The user also requested README previews and
an AI-assistance disclaimer. Four supplied gameplay PNGs are copied unchanged
to `docs/images/gameplay-01.png` through `gameplay-04.png`; captions distinguish
gameplay from the editor UI and note that some captures predate 00.26. Packaging
includes these images to preserve offline README links. The disclaimer records
AI-assisted development of hand-coded software, not runtime AI generation.

Publish the completed source, tests, documentation and these preview PNGs to
`origin/main` (`nachotacos69/GE2RBMission`). Do not include supplied logs/projects
or generated game/build files. No new tag/release was requested. No additional
installed-game modification is needed.

Next: monitor new reports; complete matrix coverage remains as noted above.
Two existing nonfatal compiler format-truncation warnings remain in title/error
display paths. No background jobs are running.

## Ghidra workspace and bounded queries

All eight requested exports are complete: EBOOT, god, god_menu, god_game,
god_g998_Result, god_g999_Base, missionorder and god_g000_Field. There are
isolated decompile failures; an exported C file is not proof of perfect typing.
Private `god_*`/`main_*` names are NID-derived, not recovered source symbols.

```bash
python3 -B tools/query_decompiled.py missionorder --report
python3 -B tools/query_decompiled.py missionorder --function FUN_81016902 --lines 140
python3 -B tools/query_decompiled.py god --function god_5DDF4922 --lines 40
python3 -B tools/query_decompiled.py eboot --xrefs getSurvivalDBMissionCntx --rows 8
```

Exports/logs: `$HOME/GE2RB_USA/{decompiled,logs}/`. Keep generated dumps outside
git; quote only short verified excerpts with module, function and address.
One Ghidra writer at a time. **No subagents unless explicitly requested.**
