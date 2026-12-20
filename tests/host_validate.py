#!/usr/bin/env python3
"""Validate the host-built PCSE00789 rePatch tree (resources from host_rb_test)."""
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
from ge2rb_game import GameTree
from ge2rb_kst import Kst
from ge2rb_tr2 import Tr2


def module_entry(module, lang, suffix):
    for entry in module.entries[lang][2]:
        if entry.label.endswith(suffix):
            return entry
    raise AssertionError(f'missing {suffix} in locale {lang}')


def read_table(module, lang, suffix):
    return Tr2(module.read_entry(module_entry(module, lang, suffix)))


def main(root):
    with GameTree(root) as g:
        tables = [Kst(g.db.read_entry(g.db.find(lang, 2, 'mission.kst')), 312)
                  for lang in range(3)]
        assert [len(t.rows) for t in tables] == [956, 956, 956]
        assert 562 in tables[0].rows and 30562 in tables[0].rows
        clone_row = tables[0].rows[30562]
        assert struct.unpack_from('<H', clone_row, 0)[0] == 30562
        assert clone_row[4] == 2 and clone_row[5] == 4
        assert struct.unpack_from('<H', clone_row, 0x08)[0] == 1
        assert struct.unpack_from('<H', clone_row, 0x0a)[0] == 0
        assert clone_row[0x0c:0x16] == bytes(10)
        assert struct.unpack_from('<H', clone_row, 0xf0)[0] == 7
        clone_module_index = struct.unpack_from('<H', clone_row, 0xe0)[0]
        raw_table = g.game.read_entry(g.game.find(0, 5, 'MissionModuleID_tbl'))
        assert len(raw_table) == (722 + 1) * 4
        clone_slot = struct.unpack_from('<I', raw_table, clone_module_index * 4)[0]
        slot_entry = g.game.entries[0][0][clone_slot]
        assert slot_entry.label == '562_Park_Custom01.res'
        assert tables[0].mission(30562)['title'] == 'Cloned Whetstone'
        assert tables[1].mission(30562)['title'] == 'Clone de Whetstone'
        result_tables = [Kst(g.result.read_entry(g.result.find(lang, 2, 'mission.kst')), 312)
                         for lang in range(3)]
        assert [len(t.rows) for t in result_tables] == [956, 956, 956]
        assert result_tables[0].mission(30562)['title'] == 'Cloned Whetstone'
        assert result_tables[1].mission(30562)['title'] == 'Clone de Whetstone'

        donor = g.mission_module(562)
        clone = g.mission_module(30562)
        assert donor.label.endswith('562_Park_NormalRank01.res')
        assert clone.label.endswith('562_Park_Custom01.res')
        assert donor.label != clone.label
        for lang in range(3):
            en_base = module_entry(donor, lang, 'en_base.tr2')
            assert '562_Park_NormalRank01' in en_base.label
            assert '562_Park_NormalRank01' in module_entry(donor, lang, 'en_trig_group.tr2').label
            en_clone = module_entry(clone, lang, 'en_base.tr2')
            assert '562_Park_Custom01' in en_clone.label
            assert '562_Park_NormalRank01' not in en_clone.label
            assert '562_Park_Custom01' in module_entry(clone, lang, 'en_trig_group.tr2').label

            dtab = read_table(donor, lang, 'en_base.tr2')
            ctab = read_table(clone, lang, 'en_base.tr2')
            eid = dtab.ids[0]
            dh = struct.unpack('<4I', dtab.cell_by_id('en_base_hp', eid))[0]
            ch = struct.unpack('<4I', ctab.cell_by_id('en_base_hp', eid))[0]
            assert dh == 123456, dh
            assert ch == 222302, ch
            dd = dtab.cell_by_id('en_base_display_name', eid).rstrip(b'\0').decode()
            cd = ctab.cell_by_id('en_base_display_name', eid).rstrip(b'\0').decode()
            if lang == 0:
                assert dd == 'Renamed Boxfish', dd
                assert cd == 'Clone Boxfish', cd
            else:
                assert dd == cd, (lang, dd, cd)

            dq = read_table(donor, lang, 'quest_flow.tr2')
            cq = read_table(clone, lang, 'quest_flow.tr2')
            assert dq.cell_by_id('quest_flow_enemy_entry_number', 1)[0] == 3
            assert cq.cell_by_id('quest_flow_enemy_entry_number', 1)[0] == 1
            assert dq.cell_by_id('quest_flow_enemy_entry_volume', 1).rstrip(b'\0') == b'FIX_Enemy_Entry_0008'
            assert cq.cell_by_id('quest_flow_enemy_entry_volume', 1).rstrip(b'\0') != b'FIX_Enemy_Entry_0008'

            label_entry = g.game.find(lang, 2, 'data-GameData-game-db-source_code_text-Tr2-source_code_text.tr2')
            label_table = Tr2(g.game.read_entry(label_entry))
            raw = label_table.cell_by_id('source_code_text', 1096)
            assert raw.decode('utf-16le').rstrip('\0') == 'Custom Missions'

        for label in ('NPC.fpth', 'npc_ai_seq.nas', 'col.ml', 'geometry_volume.gmvl'):
            dvals = [donor.read_entry(e) for e in donor.entries[0][2] if e.label == label]
            cvals = [clone.read_entry(e) for e in clone.entries[0][2] if e.label == label]
            assert dvals and dvals == cvals, label
        # Stock module class replacement/deletion, spawn deletion and BGM replacement.
        edited = g.mission_module(21128)
        eb = read_table(edited, 0, 'en_base.tr2')
        assert eb.ids == (1, 2, 3, 4, 5, 6, 7, 8)
        names = [eb.cell_by_id('en_base_name', i).rstrip(b'\0').decode() for i in eb.ids]
        assert names == ['BoxFish_1', 'OgreTail_Thunder_1', 'OgreTail_Thunder_2',
                         'CocoonMaiden_Ice_1', 'ZakoWalker_1', 'ZakoCannon_1',
                         'ZakoCannon_2', 'Devil_1'], names
        qf = read_table(edited, 0, 'quest_flow.tr2')
        assert qf.ids == (1, 2, 4, 5)
        assert [qf.cell_by_id('quest_flow_enemy_entry_class_id', i)[0] for i in qf.ids] == [5, 8, 3, 3]
        assert qf.cell_by_id('quest_flow_start_reaching_quest_ids', 4) == b''
        for table, expected in (('EnemyList_tbl', (3, 4, 4, 6, 51, 8, 8, 9)),
                                ('Smi_tbl', (32, 33, 33, 35, 52, 37, 37, 38)),
                                ('FieldBgm_tbl', (10, 11, 12, 13, 14))):
            raw = edited.read_entry(edited.find(0, 5, table))
            assert struct.unpack(f'<{len(raw)//4}I', raw) == expected, table
        for lang in range(3):
            assert len(edited.entries[lang][2]) == 53
            assert edited.entries[lang][2][51].label == 'MS_105N_zako_walker.res'
            assert edited.entries[lang][2][52].label == 'state_meta_info.emi'
            assert edited.entries[lang][2][51].location >> 28 in (12, 13)

    print('host build validation passed: independent custom module, Custom category label, class/spawn/BGM edits, field assets preserved')


if __name__ == '__main__':
    main(Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / 'build/host_test_root')
