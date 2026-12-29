# PCSE00789 executable overrides and Mission Order

Target: **GOD EATER 2 RAGE BURST USA, PCSE00789 APP_VER 01.01**.
Current working changes are unreleased; see [changelog](../../changelog.md).

## 1. Current 00.26 test candidate

| Item | Actual state |
| --- | --- |
| Game top-level menu | Six stock entries, then **Custom Missions** below **Special Missions** |
| Custom placement | Direct custom list; no Extras/rank submenu; disabled without custom missions |
| Internal parser | Still types 0–5 and the original allocation; UI identity 6 maps to type 2/category 7 |
| Extras | Reserved category 7 excluded; genuine populated stock categories retained |
| Editor Custom browser | Local draft view; independent of the game's menu |
| Validation | Relocation replay and patched ARM instruction tests pass; user reports refreshed candidate working; complete device test matrix not recorded |

Implementation is in `tools/missionorder_menu.{S,ld,py}` and the guarded builder.
Do not expand the parser to a new KST type or restore broad assertion bypasses.

## 2. Custom module binding and IDs

```text
mission.kst row +0xe0 (u16)
  → god_game.res group-5 MissionModuleID_tbl word
    → god_game.res group-0 mission module slot
```

All 955 stock rows match this route. The filename prefix's agreement with
`mission_id % 10000` is a stock observation, **not the runtime lookup rule**.
`god_21E260A9` and `god_0D514B60` are the row-access functions used by callers;
the Python implementation is `GameTree.mission_module` in `tools/ge2rb_game.py`.

Clones copy donor resources into unused group-0 slots (13 stock TrialMission
slots, 676–688), append module-table words in all locale directories, and
rewrite archive/TR2 identifiers. Example:

```text
donor 20562 → 562_Park_Custom01.res
data-GameData-mission-562_Park_Custom01-db-enemy-Tr2-en_base.tr2
```

Clone IDs use unused **20000–29999** values, normally **21313+**, not 30000+.
The following is a **verbatim excerpt** from module `god`,
`god_5DDF4922` at **0x8101d374**:

```c
  uVar1 = 0;
  if ((19999 < param_1) && (param_1 < 30000)) {
    uVar1 = 1;
  }
  return uVar1;
```

Reproduce: `python3 -B tools/query_decompiled.py god --function god_5DDF4922 --lines 40`.
This is the free/story classifier; do not confuse it with the availability
filter `FUN_810005cc` in missionorder. Old draft-ID migrations also remap chains.

## 3. Why Defense Unit can appear

Stock Extras rows occupy categories 1–5. The stock localized label at
`source_code_text` row **1095** is “Return of the Defense Unit”; **1096** is
the unused “Category 6”, formerly rewritten to “Custom Missions”. The 00.26
resource compiler preserves the complete stock table byte-for-byte.
The category label index is `category - 1`, beginning at row 1090.

Current clones use type **2**, category **7**. `missionorder_9E1F1070`,
**0x81000ce4**, returns the **highest occupied category**, not a population
count. **Verbatim excerpt**, module `missionorder`:

```c
  iVar1 = 0;
  iVar3 = 1;
  do {
    if (0 < *piVar2) {
      iVar1 = iVar3;
    }
    iVar3 = iVar3 + 1;
    piVar2 = piVar2 + 0x1e1;
  } while (iVar3 < 0x10);
  return iVar1;
```

Thus the old category-7 workaround exposed the intervening empty category 6
with its stock Defense Unit label. Label rendering is `FUN_8100a232` at
**0x8100a232**. The supplied `2026-12-29-185228-272786.png` confirms both rows
inside Extras; `2026-12-29-185714-358061.png` shows the six original main rows.
The user reports the narrow guard works but the empty Defense Unit row crashes.
The new route avoids exposing that empty row, rather than merely renaming it.

## 4. Relocation-safe zero-count guard, derived from stock

`tools/build_ge2rb_patches.py` requires these complete source hashes:

| Input | SHA-256 |
| --- | --- |
| `bin/missionorder.self.elf` | `82c8a95c5f36a5f5eb4d0b47424f3cae85c99677943a72fc749de7fa64156de1` |
| `self_auth.bin` | `a0e9428a03db4362f998a069650aea087eb001c2e04195b4589228fd13f0b7f8` |

The builder starts from the stock ELF each time. It does not layer changes
onto an already patched executable. Authority: `0x210000101cca0315`.

In `FUN_8101e41e` (**0x8101e41e**, asserted source name
`update_mission_array_task`), `r7` is the count and `r8` starts at zero.
Keep the stock `cmp r7,#0` at **0x8101e4ca** and positive-count `bgt` at
**0x8101e4cc**. Zero-count handling uses these two 16-bit edits (the menu hooks
are separate):

| Address | Stock → replacement bytes | New instruction |
| --- | --- | --- |
| `0x8101e4d2` | `00 97` → `0c d1` | `bne 0x8101e4ee` (negative → fatal assertion) |
| `0x8101e4dc` | `29 1c` → `b3 e0` | `b 0x8101e646` (zero → publish empty result) |

```asm
; Relevant instruction listing, not verbatim decompiled C.
cmp  r7, #0
bgt  0x8101e500       ; stock positive-count path, entirely unchanged
movw r0, #0xd4e0     ; stock, relocated by the loader; preserves CMP flags
bne  0x8101e4ee       ; new: only negative counts reach the fatal assertion
movw r3, #0xd4c4     ; stock, relocated; flags preserved
movt r0, #0x8102     ; stock, relocated; flags preserved
b    0x8101e646       ; new: zero count, r8 still null, no allocation
```

The stock checks at **0x8101e54c** and **0x8101e632** retain `08 d1`.
Earlier builds replaced these with unconditional branches, masking positive
allocation failures too. The complete positive-count body is now stock.

### List-loading crash in the interim eight-byte hook

The user reported a game crash loading lists after the initial safety build.
The supplied `editor.log` confirms successful loading of two drafts and a
successful build/SELF copy, but is **not a game crash trace**. Both drafts
(`21313` “Devil's Night”, `21314` “Heavy Riot”) also build and validate on the
host in all three locales. Neither observation proves gameplay correctness.

The initial hook replaced eight bytes at `0x8101e4cc`, overwriting the MOVW
at **0x8101e4ce**. The unchanged format-1 relocation record at ELF file offset
**`0x36414`** (`01 2f e0 4c 1e 80 53 0b`) targets that MOVW with type
**47 / R_ARM_THM_MOVW_ABS_NC**, symbol segment 0, addend `0x2d4e0`.
Replaying it at the original segment bases reproduces corruption:

```text
Broken hook on disk:     00 f0 bb 80 16 dc 0c e0
After loader relocation: 00 f0 bd 80 e0 cc 0c e0
```

This is a confirmed defect in the interim patch and a credible explanation
for the reported list-loading crash; no game PC/backtrace was supplied to
attribute every possible crash to it. Do not deploy that eight-byte hook.
The corrected edits avoid all **6,441** loader writes without changing any
relocation record. `tools/vita_relocations.py` deliberately supports only the
formats 0/1 and ARM types 2/47/48 present in this hash-guarded input, failing
closed on others. In compact format 1, word 2 has **10 offset bits and 22
addend bits**; the historical SDK header's 20/12 split does not match this input.
Public format reference: [Vita3K relocation.cpp](https://github.com/Vita3K/Vita3K/blob/master/vita3k/kernel/src/relocation.cpp),
`EntryFormat0/1`, `write_thumb_mov_abs`, and `relocate` cases 0/1.

Verification: `python3 -B tests/test_executable_patches.py` checks the source
hash, bytes, exact reverse patch, every relocation target and replay at three
load layouts. It reproduces the broken hook's corruption and steps the narrow
CMP/MOVW/MOVT/branch guard subset for zero, positive and negative counts.
This is **not a full CPU/game emulator or physical-device validation**.
Rebuild the supplied fixture with:

```bash
python3 -B tests/test_host_backend.py --project /storage/emulated/0/GE2RB/logs/project.bin
```

## 5. Seventh entry: evidence, implementation and limits

All functions below are in the local `missionorder.self.elf.c` export.

| Function / address | Evidence and consequence |
| --- | --- |
| `FUN_81016902` / `0x81016902` | Creates six UI rows, sets `Count=6`, loops over six labels from `0x8102f0b4` (source-code-text 1130–1135) |
| `FUN_810167ce` / `0x810167ce` | Selected-row display reads dynamically allocated list state; exercised with index 6 |
| `missionorder_C4FB8612` / `0x810007fa` | Allocates `0x2a468`, buckets types 0–5 and sorts six type blocks |
| `missionorder_80285B09` / `0x81000af4` | Indexed mission lookup bounds types to 0–5 |
| `missionorder_133007EA` / `0x81000bfa` | Mission count lookup bounds types to 0–5 |
| `FUN_8101e6b6` / `0x8101e6b6` | Difficulty dispatch supports six stock types |
| `FUN_8101e41e` / `0x8101e41e` | Mission-array dispatch supports six stock types |
| `missionorder_4516ED1B` / `0x81002098` | Types 3/5 skip difficulty; new hook includes virtual UI type 6 |
| `missionorder_DC0B827C` / `0x81002368` | Back navigation also needs the direct-list exception |
| `FUN_8101c4b8` / `0x8101c4b8` | Confirmed mission lookup switch also needs UI identity 6 |
| `missionorder_C8389DBC` / `0x8101e976` | Initializes 16-byte enable vector and restores saved type/rank/mission |

**Verbatim excerpt**, `FUN_81016902`:

```c
  ui_71C37F8F(piVar8,6,0,param_1[0x17],0);
  ui_283E2475(piVar8,"Count",6);
  iVar5 = 0;
  puVar6 = &DAT_8102f0b4;
```

Reproduce bounded evidence:

```bash
python3 -B tools/query_decompiled.py missionorder --function FUN_81016902 --lines 140
python3 -B tools/query_decompiled.py missionorder --function missionorder_C4FB8612 --lines 150
python3 -B tools/query_decompiled.py missionorder --function FUN_8101e6b6 --lines 180
python3 -B tools/query_decompiled.py missionorder --function missionorder_9E1F1070 --lines 45
```

### Virtual identity, without a seventh parser block

- Constructor allocation, `Count` and population loop change 6 → 7 at
  **0x8101699e / 0x810169b0 / 0x81016a4e**. Six stock label keys remain intact.
  The hook at **0x810169d4** supplies the seventh UTF-8 label directly. EBOOT
  `main_EE61E4DF` (**0x810289e2**) calls `FUN_810296fc` (**0x810296fc**) /
  `FUN_810293ea` (**0x810293ea**, asserted `tr2GetUtf8StringAHR`): runtime text
  is UTF-8, not the UTF-16LE bytes used in the stored TR2.
- Count/index wrappers at **0x81000bfa / 0x81000af4** map UI 6 to parser 2,
  category 7, preserving native frames and the fifth lookup argument.
  Remembered-ID lookup at **0x81000d68** checks type/category/index/count
  before dereferencing a slot, including stale/deleted clone indices.
- **0x81000ce4** scans Extras categories except reserved 7. In this exact
  stock dataset the highest real category is 5; an empty category 6 is no
  longer exposed. A legitimately populated category 6 remains visible.
- The initial enable-vector copy at **0x8101ed0a** sets existing byte 6 from
  the custom count. Native copying remains 16 bytes. Forward/back hooks at
  **0x810020a0 / 0x810023c0** skip the rank submenu for UI 6.
- Difficulty dispatch at **0x8101e700** supplies a one-list descriptor.
  Array and confirmed-row switches at **0x8101e4ae / 0x8101c516** admit UI 6
  to their shared lookup bodies without reading beyond the stock TBB tables.
- Saved selection normalization at **0x8101ed52** migrates old Extras/category-7
  selections to UI 6, clamps the old empty category 6 and invalid types, and
  returns to Standard when the selected custom/Extras bucket no longer exists.

### Segment extension and relocation audit

There is no suitable code cave in stock segment 0. Its original file/memory
size **0x2e85c** is extended to **0x2effc**, within its unused VA tail before
segment 1 at **0x8102f000**. Page-rounded allocation is unchanged. Injection
starts at **0x8102e860**; the linker enforces the bounded tail. Segment 0 stays
at VA **0x81000000**, file offset **0xe0**. Later segment file offsets shift
by **0x7a0**; their bytes, memory sizes, VAs and all relocation semantics stay
stock. No extra load segment or new loader relocations are introduced.

All injected references are PC-relative within segment 0, including BLX to
ARM import stubs. The builder rejects any instruction/payload overlap with
the 6,441 loader writes. Restoring the exact edits and removing the inserted
tail must reproduce the full original ELF byte-for-byte. `patches.json`
records every before/after edit, payload hash and menu symbols.

### Instruction execution, not just branch decoding

```bash
python3 -B tests/test_missionorder_menu.py
python3 -B tests/test_missionorder_menu.py --self path/to/missionorder.self
```

The optional test-only dependency is **Unicorn 2.1.4** (Termux source-build
command in the script header). Tests execute the patched ARM/Thumb at three
original/nonuniformly relocated layouts. Engine/UI APIs are explicit stubs;
unexpected calls and native assertions fail rather than being ignored.
Coverage includes the complete seven-row constructor and native Cross input,
selected index 6, stock/custom lookup and fifth argument, Extras isolation,
no-clone enable state, UTF-8 label bounds, forward/back, difficulty dispatch,
saved-selection migration and the complete native list builder. Counts
0/1/2/13/159/160/−1 and failed positive allocation retain intended guard paths.

This does **not** emulate the actual UI renderer/layout, resource loader,
save system, mission execution or results. Physical-game menu visibility,
launch/clear/results, Survival and all locales still need user testing.

## 6. Survival is data-driven, not an EBOOT patch

| KST field | Implemented interpretation |
| --- | --- |
| `+0x102..+0x10f` | Seven u16 continuation IDs (root is phase 1) |
| `+0x110` | u16 continuation count, editor maximum 7 |
| `+0x112` | Byte continuation flag; do not overwrite adjacent bytes |

EBOOT `FUN_8104478e` (**0x8104478e**, assert name
`getSurvivalDBMissionCntx`) reads these fields. Its asserted count ceiling of
16 does **not** establish 16 safe inline KST slots: the array starts at
`0x102` and the count starts at `0x110`, leaving room for seven IDs.
`main_DA4A5ADB` (**0x810448c6**, assert name `survivalDBSetupMission`) handles phase setup.
Clones clear inherited chains; the UI creates/links chains and edits phases.
No EBOOT survival dispatcher patch is generated.

## 7. Packaging and deployment boundaries

`make patches` produces stock and guarded FSELF baselines, the byte/reverse
manifest and matching authority under `patches/PCSE00789/01.01/`, then bundles
the guarded module/authority in `data/`. Installed sources stay untouched.
After a successful nonempty Build, the editor stages authority files first
and `bin/missionorder.self` last. Failures are reported; resource and executable
publication are separate operations, not a cross-file atomic transaction.
Deleting drafts or restoring stock resources does not remove existing SELF
overrides. Do not assume a stock resource restore resets executable code.

For the 00.26 candidate, install the matching VPK and copy the distribution's
`data/` files to **`ux0:data/GE2RBMission/`**, then Build saved drafts again and
restart the game. Rebuilding also removes the former custom label rewrite.
Updating only the rePatch copy
leaves the old editor-data copy able to overwrite it on the next Build. The
authority data is unchanged. Do not replace `project.bin` or delete drafts.
