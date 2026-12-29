# Changelog

This is the release history for PCSE00789 / APP_VER 01.01, newest first.
Earlier entries describe the implementation **at that time**, not current
instructions. In particular, old clone-ID ranges, icon interpretations and
assertion workarounds were superseded. There are no reconstructed entries for
undocumented builds `00.01` or `00.08`.

Historical validation below is the validation recorded for each build, not a
claim that every older package was rerun during the current session. No entry
implies physical-Vita gameplay validation unless explicitly stated.

## Unreleased 00.26 candidate — 2026-12-29

### Added / changed

- Seventh top-level **Custom Missions** row below **Special Missions**. It
  opens the custom list directly, skips the rank submenu in both directions,
  and is disabled when the custom bucket is empty.
- Uses a virtual UI identity, not a new KST/parser type. Stock parser allocation
  and six type blocks remain unchanged; all count/index/selected-mission paths
  map the new entry to the existing type-2/category-7 bucket.
- Extras excludes that reserved bucket, eliminating the intervening empty
  **Return of the Defense Unit** row without renaming stock text. A genuinely
  populated stock category 6 is retained. Rebuild resources to restore the old
  rewritten category-7 label to its stock contents.
- Saved old Extras/custom selections migrate to the new entry; stale indices
  are bounds-checked, and no-custom/invalid selections return to Standard.

### Fixed

- Rebuilding custom Survival chains from previously generated game inputs no
  longer fails with `Clone ID ... already exists`. KST and DLC-identity cleanup
  share one signature check for standalone clones and hidden continuation
  phases; stock Survival rows and genuine ID collisions remain protected.
- Publication rollback tracks backups and installed targets separately. It no
  longer deletes an untouched prior resource when an earlier rename fails.
- Failed draft saves and deletions restore the live draft list. Closing the
  editor no longer unconditionally rewrites the project.
- Missing/corrupt catalog initialization or failed project recovery cannot
  authorize replacing saved work. Incomplete legacy projects try complete
  backups rather than immediately migrating a truncated primary over `.prev`.
- Building an empty project offers a stock resource-pair restore, so deleting
  the final draft need not leave its resources deployed indefinitely.
- Browser headings use the returned rank label instead of uninitialized stack
  text for Custom, Extras and GE2RB Missions, including after Build.
- Executable copies are individually staged/read back; authority-copy errors
  reach the result screen. Resource finalization always closes its stream,
  including flush/sync failures.
- The Mission Order guard now handles **zero counts only**; positive allocation
  failure and null-array assertions are retained. Negative counts still assert.
- Corrected the interim guard's list-loading regression: its eight-byte hook
  overwrote a MOVW still targeted by the Vita loader. Two short edits now avoid
  all relocation writes; the complete positive-count path remains stock.

### Documentation and tests

- README separates installation, workflow, controls, recovery and limits from
  this release history. Distributed documentation keeps relative links intact.
- Added four user-supplied gameplay previews and an AI-assistance disclaimer
  clarifying that the hand-coded editor/compiler use no runtime AI. Preview
  images are included in packaged documentation so README links work offline.
- Research separates observed data, decompiler evidence and open questions;
  corrects clone IDs, survival capacity and typed-pointer runtime offsets.
- `AGENT.md` forbids subagents unless the user explicitly requests them.
- Added production-helper regressions for rename failures, recovery, save/delete
  rollback and all browser headings; executable-byte/control-flow checks and
  a reproducible host-backend test runner. The executable suite now reproduces
  the old hook's corruption and replays all 6,441 loader writes at three load
  layouts. The supplied two-draft project builds/validates in all three locales.
- Added clone-Survival regressions for seven continuation phases, repeated
  builds, unlink/deletion, stock-row preservation and genuine ID collisions.
  The supplied four-draft Survival project builds from stock and from its own
  generated output with byte-identical localized KST/DLC tables and stable
  module bindings; supplied files are not modified.
- Added optional Unicorn 2.1.4 instruction execution at three relocated layouts:
  complete seven-row constructor and input handler, native list builder,
  stock/custom lookups, no-clone enable state, labels, navigation and selection
  migration. Zero, negative, maximum and failed-positive-allocation paths run
  with engine/rendering calls stubbed; this is not a full game emulator.

### User confirmation and remaining coverage

- The user reports the refreshed candidate working. The latest supplied editor
  log confirms all four drafts rebuilt successfully in 17 seconds and executable
  override installation completed without errors. The project is unchanged.
- All six host suites and the supplied-project build/rebuild checks were rerun
  successfully before source publication. A complete physical-Vita test matrix
  across locales, mission clear/results and storage failures is not recorded.
  This remains an untagged test candidate, not a release.

## 00.25 — 2026-12-22

### Changed

- Added `GE2RBD09`: zlib/DEFLATE over the existing version-08 records, with
  schema/codec/count/raw-size/packed-size checks and bounded decompression.
  Formats 02–08 migrate; older builds cannot read newly saved format 09.
- Unchanged project writes are skipped. Changed writes stage/verify output and
  backups; recovery avoids rotating a bad primary over a known-good `.prev`.
- Interned exact variable-pool blocks within each KST locale; blockzip decode
  inflates directly into its bounded final buffer.

### Measurements and validation

- Supplied two-draft project: **86,232 → 2,322 bytes (97.3% smaller)** with
  byte-exact record recovery. Host KST compressed payloads shrank 17.5%, 11.1%
  and 16.3%; 958 rows × 3 locales retained their logical contents.
- Kept default archive compression: miniz level 10 saved only about 0.17–0.18%
  versus level 6 for roughly 60–70% more host CPU on the measured KST inputs.
- Recorded checks: project/storage regression suite, read-only formats,
  backend build/validation and Vita package build.

## 00.24 — 2026-12-22

### Added

- Solo versus 4-player/NPC support-roster editing at KST `+0x11c`; empty stock
  rosters can receive the standard 45 `(class, flag)` pairs.
- Eight localized `StartVolumeName_str` entry points, independent for clones.
- US QWERTY on-screen keyboard while retaining touch, Symbols, Shift/Caps,
  accelerated deletion, Keep and Cancel.

### Compatibility and validation

- Format 08 stores the roster mode and entry-point names; earlier formats
  migrate. Recorded checks: host backend, format tests and Vita packaging.

## 00.23 — 2026-12-21

### Fixed

- Deleting all quest rows no longer restores the original table when the
  preview's filtered result is empty. Empty tables retain template columns.
- The last draft spawn row can be deleted; Select can add a new row to an
  empty preview, with correct source/view IDs.
- Reproduced against the supplied project with every stock quest class deleted.
  Recorded checks: host/format regressions and Vita package.

## 00.22 — 2026-12-21

### Changed

- Triangle deletes a quest row from both the spawn list and rule editor via
  one shared helper; confirmation controls and selection clamping improved.
- Added a full-screen scrollable quest guide and larger shortcut/help text.
- Function/data sections and linker garbage collection keep the expanded guide
  inside Vita's segment layout. Host/format and Vita build checks recorded.

## 00.21 — 2026-12-21

### Fixed and improved

- Enemy lists use effective class IDs rather than donor-model ordering;
  deleted/replaced/added states and spawn picker labels match applied values.
- Expanded rule, lifecycle and prerequisite guides, including a Q1→Q2 recipe.
- Hardened font-cache reset, build progress-string synchronization and worker
  stack sizing. These changes did not fix the separate heading-buffer bug
  discovered on 2026-12-29. Host/format and Vita checks recorded.

## 00.20 — 2026-12-21

### Fixed

- Quest previews distinguish compacted view IDs from original/synthetic source
  IDs after class changes and deletions.
- Overrides map back to source rows; prerequisite renumbering and preview/build
  parity no longer shuffle or drop edited values.
- Recorded checks include focused host regressions, format tests and packaging.

## 00.19 — 2026-12-21

### Added

- Select creates synthetic spawn rows stored in existing format-07 override
  slots; no new project-format version was required.
- Six-slot prerequisite editor and condition-dependent inactive-field handling.
- Validation uses reserve pools, class family/entry limits, field volumes and
  timer/delay rules; rejects inactive values and malformed added rows.
- Host cases cover additions, prerequisite remaps and reserve/inactive/count
  rejection; user-project and Vita builds were recorded.

## 00.18 — 2026-12-21

### Improved

- Cross-field imports replace every existing route payload, including
  duplicate-name/data FPATH entries, and adapt patrol/feeding STBL data.
- Added controller repeat, touch keyboard controls and accelerated deletion.
- R opens survival phases directly without clearing their chain relationship.
- Recorded validation covers route replacements and host/format/Vita builds.

## 00.17 — 2026-12-21

### Fixed

- Repacked inline Pres group-5/6 payloads inside each locale's directory region,
  the region actually copied by the runtime loader.
- Rewrote affected pointers/descriptors instead of leaving `DbList_tbl` and
  other tables outside the loaded directory buffer.
- Added host directory-range checks; this addressed the build-00.16
  mission-start pointer failure, not a claim of complete gameplay validation.

## 00.16 — 2026-12-21

### Changed and fixed

- Custom IDs moved to the true free-mission range **20000–29999**, starting
  after stock free ID 21312; older 30000+ draft IDs and chain references migrate.
- Field swaps rename labels correctly, refresh pointers after reallocations,
  copy destination BGM defaults and retire obsolete model/Smi entries.
- Addressed follow-up field-54/model loading failures. Host/format and Vita
  packaging checks were recorded; later work still corrected inline pointers.

## 00.15 — 2026-12-21

### Fixed and improved

- Preserved unused resource entries (`names_ptr=0`) instead of making the
  runtime attempt to load locator zero at mission start.
- Browser lists all stock free/story variants, filters with L/R and caches
  counts instead of rescanning every frame.
- Module identifiers use the donor's suffix rather than the full clone ID;
  DLC/check diagnostics improved. Recorded host/format/Vita checks.

## 00.14 — 2026-12-20

### Fixed

- Updated each localized TOC entry independently, preserved unused entries and
  relocated inline group-5/6 data during directory rebuilding.
- Extended `MissionModuleID_tbl` inside all stored locale directory regions.
- Corrected free-twin clone defaults and added build/module diagnostics;
  successive runtime failures remained subjects of later fixes.
- Recorded host and package checks are structural, not a successful-play claim.

## 00.13 — 2026-12-20

### Fixed

- Title preload KST entries use dedicated selector-6 patch blocks rather than
  inline offsets resolving through the original master envelope.
- Addressed the Title blockzip decompression loop caused by that misrouting.
- BGM editing opens the game/KST on a cold start without requiring a prior
  build. Recorded host/format/Vita checks.

## 00.12 — 2026-12-20

### Changed

- Synchronized six preloaded/lookup KST copies, including Title, Demo and
  mission viewer, rather than only Base and Result.
- Added initial story-clone sanitization and diagnostics for mission-20647
  loading behavior. Free-twin cleanup and preload placement were refined later.
- Recorded host/build checks do not mean all observed runtime faults were solved.

## 00.11 — 2026-12-20

### Added

- Survival chain creation/viewing: root plus seven additional phases,
  linking/clearing and hidden-phase category handling.
- Format 07 stores chain data and migrates earlier drafts.
- Field FPATH/STBL fallback accepts destination layouts missing a donor's
  particular route name. Recorded host/format/Vita checks.

## 00.10 — 2026-12-20

### Fixed

- Suppressed worker-thread loading overlays during Build; only the UI thread
  submits GL commands, addressing concurrent SceGxm submissions.
- Excluded stale 30000-range debug clones from catalog/enemy DB generation and
  the browser. These old IDs were later replaced by free-range IDs in 00.16.
- Recorded host checks and Vita package build.

## 00.09 — 2026-12-20

### Added and corrected

- Extracted real Aragami card icons and added expected-enemy list editing.
- Corrected KST `+0x11c` to support-NPC pairs, not enemy cards; actual cards
  use `+0xf8/+0xf9`. Format 06 drops the earlier mislabelled edit.
- Distinguished order keys from clear flags and corrected timer presentation.
- The then-new 31299+ clone allocation was **superseded by 00.16**.
  Recorded host/format and Vita checks.

## 00.07 — 2026-12-20

### Added and fixed

- Vita 64-bit resource I/O for the 2.6 GiB package, including article and DLC
  resources beyond signed 32-bit offsets.
- Full encounter-table editing, rewards, field asset swaps and BGM loop metadata.
- Format 05 added reward arrays. The initial `+0x11c` icon interpretation was
  incorrect and corrected in 00.09; do not use it as a current layout reference.
- Recorded host feature/format tests and Vita packaging.

## 00.06 — 2026-12-20

### Added

- Up to 12 enemy classes, donor additions/replacements, class-scoped imports
  and destination-field route/patrol adaptation.
- Legal quest condition/class/volume pickers and spawn/prerequisite validation.
- Two stock/custom Link Support Device slots, article/effect/description
  rebuilding across Result/Base and three locales.
- Format 04 expands class operations and stores custom devices; clone modules
  gain version/timer/event cleanup and DLC-extension rows. Host/format/Vita checks.

## 00.05 — 2026-12-20

### Added

- Hierarchical Mission Order/rank browser and expanded class, spawn and BGM
  editing workflow.
- Worker-thread builds with progress/cancellation and result feedback.
- Format 03 migration for the expanded project data; recorded host/format and
  Vita build checks. Later releases refined controls and thread safety.

## 00.04 — 2026-12-20

### Fixed

- Moved large encounter/enemy/copy objects off the small Vita stack and used
  a 1 MiB main stack to address editor/build crash dumps.
- Corrected Triangle cloning, Select/Start building and clone donor lookups.
- Synchronized Result's localized KST copies and corrected order/category
  filtering. Recorded host/format/Vita checks.

## 00.03 — 2026-12-20

### Added

- Isolated custom module copies, embedded-label rewriting and table-based
  `+0xe0 → MissionModuleID_tbl → group-0 slot` binding.
- Hash/byte-guarded Mission Order FSELF generation with matching authority.
- Extras category-7 custom label. Initial 30000-range IDs and three broad
  assertion bypasses are historical, **not** the current recommended design.
- Recorded independent-module/locale/field-preservation host tests.

## 00.02 — 2026-12-20

### Initial usable editor

- Enemy/encounter editing, localized overrides and draft/build workflow on the
  reused generic Vita UI foundation.
- Startup graphics initialization and atlas-geometry fixes.
- Added a 2,518-class donor database from 722 modules and localized override
  compilation. Host/package checks established the baseline;
  subsequent releases corrected substantial runtime and format assumptions.
