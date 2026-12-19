# GOD EATER 2 RAGE BURST (PCSE00789 01.01) — initial workspace findings

Target supplied for this project is the North American PS Vita release
**PCSE00789, APP_VER 01.01** (`GOD EATER 2 RAGE BURST`). Inputs are read-only:

- FAGDec-converted ELF modules: `/storage/emulated/0/GE2RB/PCSE00789_FAGDEC/`
  (`eboot.bin.elf` and `bin/*.self.elf`)
- active patch pair: `/storage/emulated/0/GE2RB/{patch.rdp,system_update.res}`
- decrypted installed base + patch tree:
  `/storage/emulated/0/Vita3K/ux0/app/PCSE00789/` (`package.rdp`, `bin/`,
  `sce_sys/param.sfo`, `system.res`, `system_update.res`, and DLC `data_0..f`)

## Ghidra decompilation

Ghidra 12.2 + VitaLoaderRedux with the Vita 3.60 NID database is configured in
`$HOME/GE2RB_USA/` (`GE2RB_USA.gpr`, `decompiled/`, `logs/`,
`resources/vita-nids-360/`). `tools/analyze_vita_modules.sh` imports the
requested modules serially with `ArmElfPrxLoader` and exports pseudocode,
functions, NIDs, strings and analysis reports into that workspace. Generated
pseudocode/databases stay outside git.

## Active resource chain

`system_update.res` is the live root RES. In PCSE00789 it redirects the
`god_menu.res` root entry (all three language tables) to selector `6`
(`patch.rdp` at byte `0x44c800`). The live chain is:

```text
system_update.res (root, 3 language tables)
  -> god_menu.res    [sel 6 patch.rdp @ 0x44c800]
    -> god_game.res  [sel 6 patch.rdp @ 0x365800]
      -> god_g999_Base.res [sel 6 patch.rdp @ 0x1db800]
        -> default_db.res  [sel 4 package.rdp @ 0x22395000]
```

The base `system.res` and `package.rdp` copy of `god_menu.res` are separate
from the active patched hierarchy; readers/tests should use `system_update.res`.
Selector observed mapping: `4 = package.rdp`, `6 = patch.rdp`, `C/D = inline in
the selected RES envelope (or its linked master)`, `0 = null`. Selector `3` is
loose-file records. Patch envelopes store directory tables and carry master
links at header `0x14` (selector + 2048-byte block offset) and `0x18` (master
span) to the full base envelope in `package.rdp`; inline payloads beyond the
patch span resolve in that master (confirmed in `FUN_810189b4`, `FUN_81017f88`
and handled by `vita_res.Res`).
The `patch.rdp` file is 5,070,848 bytes in this dump and matches the supplied
`/storage/emulated/0/GE2RB/patch.rdp`.

## New multi-language `.res` layout

Compared with the earlier GE2 Vita format (PCSG00240), PCSE00789 stores language
directory tables inside each Pres envelope. Observed header (32 bytes):

- `0x00`: `Pres`
- `0x04`: zero/reserved in this release (earlier GE2 had `0x20`)
- `0x08`: marker bytes, same `08 03` prefix (e.g. `08 03 e2 23 ...`)
- `0x0c`: total locale count advertised by the envelope (3 in PCSE00789)
- `0x10`: end of all directory tables / start of payload (`0x1bbb0` in
  `system_update.res`)
- `0x14`, `0x18`: link/body fields (zero here)
- `0x1c`: stored directory table count (1 or 3 observed in this release;
  format allows up to 6)
- `0x20 + i*8`: `(table_offset, table_size)` for stored table `i` when
  `0x1c > 1`; the header size is aligned after these descriptors (`0x40` for
  3 tables). When `0x1c == 1` there is **one shared directory table for all
  locales** and the 8-group table starts directly at `0x20` with no
  descriptor array: `god_game_tree_rls.res` has `data_start = 0xa0`, group 1
  directory at `0x60` with count 1, one 32-byte TOC entry and names
  `tree.self`; `god_m000_Boot.res`, `god_m002_Movie.res`,
  `god_m999_Error.res`, `god_g996_DlcError.res` and the menu copy of
  `god_game_tree_rls.res` use the same form. The loader's exact meaning of
  `0x0c`/`0x1c` still needs decompiled confirmation.

Each locale block starts with an 8-group table of `(directory_offset, count)`
absolute offsets into the RES envelope, followed by 32-byte TOC entries and
name arrays, equivalent to the old Pres group directory. Inline selectors
`C/D` are offsets relative to the RES envelope base; group-5 entries count
32-bit words (`units * 4`). External selectors point into the RDP stores.

Only three language directory tables exist in PCSE00789, storing English,
French and Spanish text (verified from localized KST/TR2 strings). Many
external resource entries point to the same RDP extent across all three
language tables, while localized inline resources have distinct inline
offsets and data in each language table. Any writer must reproduce or update
every locale directory/pointer required by the game's locale selection.

## blz4 compression

PCSE00789 resource blobs use `blz4` instead of GE2's `blz2`:

- header (32 bytes): `blz4`, `i32 expanded_size`, 8 reserved zero bytes, MD5
  of expanded data
- repeated `u16 compressed_chunk_size` + zlib-wrapped deflate chunk
- chunks are split 64 KiB from the logical start with the first chunk being the
  remainder; stored order is `[last, first, middle...]` and decoded in order
  `[1..N-1, 0]`

Implemented in `tools/blz4.py` using Python `zlib`. Re-encoding all three
stock `mission.kst` language blobs reproduces the original compressed bytes
byte-for-byte (zlib level 9, memLevel 8).

## Mission KST (PCSE00789)

The active `mission.kst` is group 2 slot 0 of `default_db.res`; each of the
three locale tables carries its own inline blz4 blob and payload. (Updated
field layout from decompiled `godDB_copyMissionFromDB` and eboot `src/lib/kst.c`
is recorded in `STATUS.md`; KST module binding is `mission_id % 10000`.)

| locale | inline location | stored | expanded | SHA-256 prefix |
| --- | --- | ---: | ---: | --- |
| 0 (English) | `0xc0000e50` | 154,425 | 524,045 | `21d5455df6832eb1` |
| 1 (French) | `0xc0026f00` | 167,357 | 578,484 | `1a1afe34a1b7033f` |
| 2 (Spanish) | `0xc0050250` | 158,734 | 546,856 | `4c1d365dc0a91e10` |

KST header remains `kst1` + `(stride=312, count=955, bitmap_index=24,
rows_offset=4460)`, with 123 bitmap pages and maximum ID 31298 (sparse IDs
560..31298). The old 164-byte GE2 row is replaced by a 312-byte row. Rows for
the same mission ID share structural bytes up to offset `0x124`; localized
variable pointers differ per locale. Observed string pointers (locale 0
example):

- `0x11c`: u16-counted array (likely associated enemy icon/ID list; verify
  against EBOOT/missionorder code)
- `0x124`: title string
- `0x128`: description/briefing string
- `0x12c`: field/location display string
- `0x130`: objective/time/difficulty string
- `0x134`: extra context string (empty for most missions)
- `0x0f0`/`0x0f4`/`0x0f8`, `0x118`, `0x120`: other variable fields with
  per-mission structure; exact semantics pending decompiler confirmation.

All 955 rows are readable in all three languages with
`tools/ge2rb_kst.py` + `tools/inspect_ge2rb_missions.py`.

## TR2 observations

`mission_bgm.tr2` in `default_db.res` retains the `.tr2` magic/column header
format and parses with the new reader (`tools/ge2rb_tr2.py`). PCSE00789 has
49 BGM set rows (up from 41), localized per locale (names differ; IDs/schema
same), with columns `mission_bgm_name`, `mission_bgm_anagura_progress`,
`mission_bgm_resource_id`. Mission modules contain new/enlarged tables such
as localized `en_base` (71 columns, expanded 14,336 bytes for mission 562),
`en_group.tr2`, and per-language inline copies of `en_base` /
`en_trig_group` and group-5 tables; external model/field assets remain shared.

## Mission module enumeration

Active `god_game.res` group 0 has 747 entries, of which 735 start with a numeric
mission prefix. KST IDs are not the same set as module filename prefixes (many
KST IDs reuse/alias modules and some module entries are DLC/extra records); the
new row's module reference field must be recovered from decompiled code before
binding rows to module archives.

## Read-only verification

`python3 -B tests/test_ge2rb_formats.py` passes: 3-language RES tables, active
patch chain, blz4 exact roundtrip/MD5, 955-row 312-byte KST localization, and
49-row localized `mission_bgm.tr2`, plus a mission-562 module resource check.
