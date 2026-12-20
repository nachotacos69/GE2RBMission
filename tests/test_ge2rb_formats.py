#!/usr/bin/env python3
"""Read-only checks for PCSE00789 RES/blz4/TR2/KST containers."""
import hashlib
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
from blz4 import decode as blz4_decode, encode as blz4_encode, is_blz4
from ge2rb_game import GameTree
from ge2rb_kst import Kst
from ge2rb_tr2 import Tr2


def main():
    with GameTree() as game:
        assert game.system.lang_count == game.menu.lang_count == game.game.lang_count == 3
        assert game.db.lang_count == 3 and game.system.data_start == 0x1bbb0
        tables = []
        for lang in range(3):
            raw = game.db.read_entry(game.db.find(lang, 2, 'mission.kst'))
            table = Kst(raw, 312)
            custom_rows = [ident for ident, row in table.rows.items()
                           if row[4] == 2 and row[5] == 4
                           and struct.unpack_from('<H', row, 0xf0)[0] == 7]
            assert len(table.rows) - len(custom_rows) == 955
            assert table.pool >= 302420
            tables.append(table)
        assert sorted(tables[0].rows) == sorted(tables[1].rows) == sorted(tables[2].rows)
        titles = [tables[l].mission(560)['title'] for l in range(3)]
        assert titles == ['Basic Training 1', 'Entraînement de base\xa01', 'Entrenamiento básico 1']
        assert tables[0].mission(20853)['title'] == 'Dance of the Dragons'
        assert tables[1].mission(20853)['title'] == 'Dance des dragons'
        assert tables[2].mission(20853)['title'] == 'Baile de dragones'
        for ident in (560, 562, 20853, 31298):
            rows = [tables[l].rows[ident] for l in range(3)]
            # Localized variable-pool pointers at +0x11c..+0x134 legitimately
            # differ between rebuilt locale tables.
            for off in list(range(0, 0x11c, 4)) + list(range(0x138, 292, 4)):
                assert rows[0][off:off + 4] == rows[1][off:off + 4] == rows[2][off:off + 4]
        bgm = []
        for lang in range(3):
            raw = game.db.read_entry(game.db.find(lang, 2, 'data-GameData-g999_Base-db-mission-Tr2-mission_bgm.tr2'))
            table = Tr2(raw)
            assert len(table.ids) == 49 and table.column_list == [
                'mission_bgm_name', 'mission_bgm_anagura_progress', 'mission_bgm_resource_id']
            bgm.append(table.cell_by_id('mission_bgm_name', 2).rstrip(b'\0').decode())
        assert bgm == ["Blood's Guidance", 'La Voie du sang', 'Guía de Sangre']
        raw = game.db.read_entry(game.db.find(0, 2, 'mission.kst'))
        entry = game.db.find(0, 2, 'mission.kst')
        store, at, size = game.db.extent(entry)
        stored = store.read(at, size)
        assert is_blz4(stored)
        if not custom_rows:
            assert blz4_encode(raw) == stored
        else:
            assert blz4_decode(stored) == raw
        assert hashlib.md5(blz4_decode(stored)).digest() == stored[16:32]
        assert game.menu.link == (0x40135a83, 0x1211d0)
        assert game.game.link == (0x40134c47, 0x6b92b0)
        assert game.system.link == (0, 0)
        skill = game.game.find(0, 2, 'skill.kst')
        skill_raw = game.game.read_entry(skill)
        assert skill_raw[:4] == b'kst1' and len(skill_raw) == skill.expanded
        module = game.mission_module(562)
        assert module.lang_count == 3
        assert module.label.endswith('562_Park_NormalRank01.res')
        assert game.mission_module(10815).label.endswith('815_Dam_NormalRank07.res')
        assert game.mission_module(20853).label.endswith('853_EDEN_after_DlcChallenge25.res')
        assert game.mission_module(31298).label.endswith('1298_EDEN_after_DlcChallenge675.res')
        # Pres inline group-5/6 tables live inside each locale directory table.
        for mid in (562, 21290):
            mod = game.mission_module(mid)
            assert mod.table_count == 3
            for lang in range(mod.total_languages):
                lo, hi = mod.tables[lang]
                hi += lo
                for group in (5, 6):
                    for entry in mod.entries[lang][group]:
                        if entry.location >> 28 not in (11, 12, 13):
                            continue
                        rel = entry.location & 0xfffffff
                        stored = entry.units * 4 if group == 5 else entry.units
                        assert lo <= rel and rel + stored <= hi, (mid, lang, entry.label)
        # Every KST row binds through +0xe0 -> MissionModuleID_tbl -> group-0 slot.
        module_table = struct.unpack_from(
            f'<{len(game.game.read_entry(game.game.find(0, 5, "MissionModuleID_tbl"))) // 4}I',
            game.game.read_entry(game.game.find(0, 5, 'MissionModuleID_tbl')))
        for ident, row in tables[0].rows.items():
            index = struct.unpack_from('<H', row, 0xe0)[0]
            assert index < len(module_table)
            slot = module_table[index]
            label = game.game.entries[0][0][slot].label
            if ident in custom_rows:
                assert '_Custom' in label, (ident, label)
            else:
                assert label.startswith(f'{ident % 10000}_'), (ident, label)
        # Unused Mission Order category label and data-driven Survival chain fields.
        for lang in range(3):
            text = Tr2(game.game.read_entry(game.game.find(
                lang, 2, 'data-GameData-game-db-source_code_text-Tr2-source_code_text.tr2')))
            assert text.cell_by_id('source_code_text', 1096).decode('utf-16le').rstrip('\0')
        row = tables[0].rows[20857]
        assert struct.unpack_from('<H', row, 0x110)[0] == 4
        assert struct.unpack_from('<4H', row, 0x102) == (20858, 20859, 20861, 20862)
        assert struct.unpack_from('<H', row, 0x112)[0] == 1
        # Multi-mission samples across all six Mission Order types parse cleanly;
        # the Result module carries an identical mission.kst lookup copy.
        for ident in (560, 562, 20853, 20857, 20821, 21147, 21235, 21249, 31276):
            sample = game.mission_module(ident)
            assert sample.lang_count == 3
            assert any(e.label.endswith('en_base.tr2') for e in sample.entries[0][2])
            assert any(e.label.endswith('quest_flow.tr2') for e in sample.entries[0][2])
            assert len(Tr2(sample.read_entry(next(e for e in sample.entries[0][2]
                                                   if e.label.endswith('quest_flow.tr2')))).column_list) == 20
        for lang in range(3):
            assert (game.result.read_entry(game.result.find(lang, 2, 'mission.kst')) ==
                    game.db.read_entry(game.db.find(lang, 2, 'mission.kst')))
        tree = game.game.child(game.game.find(0, 0, 'god_game_tree_rls.res'))
        assert tree.table_count == 1 and tree.lang_count == 3
        assert [e.label for e in tree.entries[2][1]] == ['tree.self']
        index = next(i for i, e in enumerate(module.entries[0][2]) if e.label.endswith('en_base.tr2'))
        assert module.entries[0][2][index].location != module.entries[1][2][index].location
        for lang in range(3):
            entry = module.find(lang, 2, 'quest_flow.tr2')
            table = Tr2(module.read_entry(entry))
            assert len(table.ids) == 4
            values = [table.cell_by_id('quest_flow_enemy_entry_volume', ident).rstrip(b'\0').decode() for ident in table.ids]
            assert all(v for v in values)
    print('GE2RB formats passed: 3-language RES tables, blz4 integrity, 955 stock KST rows plus valid custom rows, and 49-row localized TR2.')


if __name__ == '__main__':
    main()
