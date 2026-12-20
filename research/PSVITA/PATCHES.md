# PCSE00789 executable overrides and custom mission naming

Target: GOD EATER 2 RAGE BURST USA, PCSE00789 APP_VER 01.01.

## Custom module identifier and lookup

A mission module archive in `god_game.res` group 0 is named
`[ID]_[FIELD]_[RankType][index].res`, for example
`562_Park_NormalRank01.res`, `815_Dam_NormalRank07.res`, or
`853_EDEN_after_DlcChallenge25.res`. Its localized TR2 entries embed the same
identifier (without `.res`):

```text
data-GameData-mission-562_Park_NormalRank01-db-enemy-Tr2-en_base.tr2
data-GameData-mission-562_Park_NormalRank01-db-enemy-Tr2-en_trig_group.tr2
```

Runtime resolution is data-driven, not filename-prefix-driven:

1. `god_21E260A9` / `god_0D514B60` return a `mission.kst` row pointer (or an
   indexed row).
2. `mission.kst` row `+0xe0` (u16) is an index into `god_game.res` group-5
   `MissionModuleID_tbl`.
3. The selected u32 word is the group-0 slot of the mission module archive.

This was verified for all 955 stock rows (row `+0xe0` indexes 0..721 map to
module prefixes `mission_id % 10000`), and `GameTree.mission_module` now uses
the same table path.

Custom clones therefore create a new module archive named
`<ID>_<FIELD>_Custom<NN>` in generation order (for example
`562_Park_Custom01.res`), rewrite the embedded TR2 labels to
`data-GameData-mission-562_Park_Custom01-...` and link the archive from an
unused `god_game.res` group-0 slot (currently slots 676..688, the 13
`TrialMission` archives not referenced by `MissionModuleID_tbl`). The slot's
name is renamed in place in all three locale tables and the new slot word is
appended to `MissionModuleID_tbl`; the clone KST row `+0xe0` points to the
new table index. The module envelope is copied from the donor, preserving its
field resources (`NPC.fpth`, `npc_ai_seq.nas`, `col.ml`,
`geometry_volume.gmvl`, `.stbl` and other assets). Custom identifiers are
shorter than all stock rank suffixes so in-place TR2 label shrinking is safe.

## Mission Order IDs and unused category

`missionorder` `missionparserParseForMissionOrder` buckets raw KST rows by
type (row byte `+4`, 0..5) and category (row `+0xf0`, 1..15 -> bucket
`category-1`), and `FUN_810005cc` filters mission IDs:

- `10000..19999` are ignored (returns 0). The old clone scheme created
  `10xxx` IDs and was invisible in Mission Order; existing drafts are migrated
  to `30000..31298` on load.
- `20000..29999` are the DLC branch (availability / DLC version checks).
- `30000..39999` are accepted for non-type-2 missions; type 2 also checks the
  rank threshold `row+8`.

`source_code_text.tr2` (god_game group 2, 3 localized TR2 blobs) holds the
mission category labels at row IDs 1090..1104. Rows 1090..1095 are six DLC
pack names; 1096..1104 are unused placeholders `"Category 6"` .. `"Category
14"` (the same unused seventh category that PCSG00240 labels `カテゴリ6`).
Custom clone KST rows are written as mission type 2 ("Extras"), category 7
(bucket 6, label row 1096), variant 4, with prerequisite slots `+0x0c..+0x15`
zeroed and `+0x08=1`, `+0x0a=0`. The resource compiler patches row 1096 to
UTF-16LE `"Custom Missions\0"` in all three locales.

`update_mission_array_task` (`FUN_8101e41e`) asserts
`mission_num > 0`, allocation non-null and array pointer non-null. Three
Thumb-2 conditional branches are made unconditional to allow an empty
category bucket:

| VA | before | after | purpose |
| --- | --- | --- | --- |
| `0x8101e4cc` | `18 dc` | `18 e0` | skip `mission_num <= 0` assert |
| `0x8101e54c` | `08 d1` | `08 e0` | skip zero-size allocation null assert |
| `0x8101e632` | `08 d1` | `08 e0` | allow null array when count is 0 |

`tools/build_ge2rb_patches.py` verifies source hash
`82c8a95c5f36a5f5eb4d0b47424f3cae85c99677943a72fc749de7fa64156de1`,
applies those guarded edits, and wraps the modified ELF into a fresh FSELF
with the FAGDec `self_auth.bin` authority `0x210000101cca0315` using
VitaSDK `vita-make-fself`. It writes `fself/bin/missionorder.self` and
`fself/self_auth.bin`, plus an unmodified-code `boot-baseline/` pair.

Deploy:

```text
ux0:rePatch/PCSE00789/bin/missionorder.self
ux0:rePatch/PCSE00789/self_auth.bin
```

## Survival / EBOOT

PCSE00789 does not use PCSG00240's executable survival dispatcher tables.
EBOOT `getSurvivalDBMissionCntx` (`FUN_8104478e`), `setupSurvivalMissionCntx`
and `survivalDBGetLastMission` (`main_DDD7EB39`) read each starter's chain
directly from its `mission.kst` row:

- `+0x102`: up to 16 continuation mission IDs (u16 array)
- `+0x110`: continuation count (u16)
- `+0x112`: continuation flag (u16; 1 for stock chains)

Stock examples: 20857 -> 20858,20859,20861,20862; 20900 -> 20901,20902,20903.
Because the chain data is in the KST row, no EBOOT survival patch is needed
for custom rows; clone rows preserve the donor's continuation fields (UI
editing of arbitrary chain phases is not yet exposed). The guard patch above
only stabilizes Mission Order's empty category handling.

Runtime boot on physical Vita / Vita3K remains unverified.


## Mission Order category mapping (clarified)

Mission Order type is KST row byte +4: 0 Standard, 1 Hard, 2 Extras, 3
Special, 4 GE2RB Missions, 5 Special Missions. Rank/category is row +0xf0:
Standard/Hard/Special/Special Missions show Difficulty 1..15 labels
(source_code_text 1070..1084); Extras shows special rank labels 1090..1104;
GE2RB Missions shows special pack labels 1110..1114. Custom clones use type 2
(Extras) and category value 7 (label index 6 -> source_code_text 1096,
"Category 6", patched to Custom Missions); category 6 between stock Extras
1..5 and custom 7 is the empty-bucket case covered by the missionorder guard.
