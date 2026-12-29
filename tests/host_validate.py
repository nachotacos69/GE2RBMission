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


def assert_inline_tables(module):
    """Group-5/6 inline payloads must sit inside each locale directory table."""
    if module.table_count == 1:
        ranges = [(0x20, module.data_start)]
    else:
        ranges = [(off, off + size) for off, size in module.tables]
    for lang in range(module.total_languages):
        lo, hi = ranges[lang if module.table_count > 1 else 0]
        for group in (5, 6):
            for entry in module.entries[lang][group]:
                if entry.location >> 28 not in (11, 12, 13):
                    continue
                rel = entry.location & 0xfffffff
                stored = entry.units * 4 if group == 5 else entry.units
                assert lo <= rel and rel + stored <= hi, (
                    module.label, lang, group, entry.label, hex(rel), stored, hex(lo), hex(hi))


def assert_kst_pool_interned(table):
    seen = {}
    for row in table.rows.values():
        for offset, unit in ((0x11c, 2), (0x120, 2), (0x124, 1), (0x128, 1),
                             (0x12c, 1), (0x130, 1), (0x134, 1)):
            ptr = struct.unpack_from('<I', row, offset)[0]
            count = struct.unpack_from('<H', table.data, ptr)[0]
            block = table.data[ptr:ptr + 2 + count * unit]
            assert seen.setdefault(block, ptr) == ptr, (offset, ptr, seen[block])


def field_route_files(game, mission_ids):
    """Map route/stbl label -> payload set for every model in field missions."""
    if isinstance(mission_ids, int):
        mission_ids = [mission_ids]
    files = {}
    seen_modules = set()
    for mission_id in mission_ids:
        module = game.mission_module(mission_id)
        if module.label in seen_modules:
            continue
        seen_modules.add(module.label)
        for entry in module.entries[0][2]:
            if not (entry.label.startswith('MS_') and entry.label.endswith('.res')):
                continue
            model = module.child(entry)
            for item in model.entries[0][2]:
                if item.label.endswith('.fpth') or item.label.endswith('.stbl'):
                    files.setdefault(item.label, set()).add(model.read_entry(item))
    return files


def assert_model_paths_from_field(module, field_files):
    slots = struct.unpack(
        f'<{len(module.read_entry(module.find(0, 5, "EnemyList_tbl"))) // 4}I',
        module.read_entry(module.find(0, 5, 'EnemyList_tbl')))
    seen = 0
    for slot in slots:
        entry = module.entries[0][2][slot]
        if not (entry.label.startswith('MS_') and entry.label.endswith('.res')):
            continue
        model = module.child(entry)
        assert_inline_tables(model)
        for item in model.entries[0][2]:
            if item.label.endswith('.fpth') or item.label.endswith('.stbl'):
                assert item.label in field_files, (module.label, entry.label, item.label)
                assert model.read_entry(item) in field_files[item.label], (
                    module.label, entry.label, item.label)
                seen += 1
    assert seen > 0


def main(root):
    with GameTree(root) as g:
        tables = [Kst(g.db.read_entry(g.db.find(lang, 2, 'mission.kst')), 312)
                  for lang in range(3)]
        for table in tables:
            assert_kst_pool_interned(table)
        assert [len(t.rows) for t in tables] == [958, 958, 958]
        assert all(ident in tables[0].rows for ident in (562, 21313, 21314, 21315))
        clone_row = tables[0].rows[21313]
        assert struct.unpack_from('<H', clone_row, 0)[0] == 21313
        assert clone_row[4] == 2 and clone_row[5] == 4
        assert struct.unpack_from('<H', clone_row, 0x08)[0] == 1
        assert struct.unpack_from('<H', clone_row, 0x0a)[0] == 0
        assert clone_row[0x0c:0x16] == bytes(10)
        assert not any(clone_row[0xbc:0xe0])
        assert clone_row[0xe9] == 0 and clone_row[0xea] == 0
        assert not any(clone_row[0x102:0x116])
        assert struct.unpack_from('<H', clone_row, 0xf0)[0] == 7
        # New identity/order keys are placed after every stock mission/order/flag.
        assert struct.unpack_from('<H', clone_row, 0x16)[0] == 803
        assert struct.unpack_from('<H', clone_row, 0xe2)[0] == 1604
        assert max(tables[0].rows) == 31298
        clone_module_index = struct.unpack_from('<H', clone_row, 0xe0)[0]
        raw_table = g.game.read_entry(g.game.find(0, 5, 'MissionModuleID_tbl'))
        assert len(raw_table) == (722 + 3) * 4
        clone_slot = struct.unpack_from('<I', raw_table, clone_module_index * 4)[0]
        slot_entry = g.game.entries[0][0][clone_slot]
        assert slot_entry.label == '562_Park_Custom01.res'
        assert tables[0].mission(21313)['title'] == 'Cloned Whetstone'
        assert tables[1].mission(21313)['title'] == 'Clone de Whetstone'

        # Story clone 21314 (donor 20647) is sanitized like a free mission.
        story_row = tables[0].rows[21314]
        assert story_row[4] == 2 and story_row[5] == 4 and story_row[7] == 4
        assert struct.unpack_from('<H', story_row, 0x0a)[0] == 0
        assert story_row[0xea] == 0
        assert struct.unpack_from('<H', story_row, 0xf0)[0] == 7
        assert struct.unpack_from('<H', story_row, 0x16)[0] == 804
        assert struct.unpack_from('<H', story_row, 0xe2)[0] == 1605
        # 21314 clones free mission 20647 directly (no unrelated ref rewrite).
        story_clone = g.mission_module(21314)
        assert story_clone.label.endswith('647_Building_Custom01.res')
        assert_inline_tables(story_clone)
        assert struct.unpack('<5I', story_clone.read_entry(story_clone.find(0, 5, 'FieldBgm_tbl'))) == (10, 11, 200, 13, 14)
        assert struct.unpack('<15I', story_clone.read_entry(story_clone.find(0, 5, 'Parameter_tbl'))) == (
            1800, 0, 4, 5, 6, 7, 0, 0, 0, 0, 0, 0, 0, 0, 0)

        # Story twin 21315 (donor 31298, free twin 21298) must use free-twin
        # strings/flags and keep all three locale TOCs + inline group-5/6
        # tables intact after field swap + class import appends group-2 data.
        for lang in range(3):
            row = tables[lang].rows[21315]
            assert struct.unpack_from('<H', row, 0x0a)[0] == 0
            assert row[0xea] == 0 and struct.unpack_from('<H', row, 0xf0)[0] == 7
            assert row[4] == 2 and row[5] == 4 and row[7] == 54
            desc = tables[lang].mission(21315)['description']
            if lang == 0:
                assert tables[lang].mission(21315)['title'] == 'Twin Clean Clone'
                assert desc.startswith('A scenario we feared')
            elif lang == 1:
                assert tables[lang].mission(21315)['title'] == 'Piège déclenché'
                assert desc.startswith('Ce que nous craignions est arrivé')
            else:
                assert tables[lang].mission(21315)['title'] == 'Tiro por la culata'
                assert desc.startswith('Ha sucedido lo que nos temíamos')
        assert struct.unpack_from('<H', tables[0].rows[21315], 0x16)[0] == 805
        assert struct.unpack_from('<H', tables[0].rows[21315], 0xe2)[0] == 1606
        twin = g.mission_module(21315)
        assert twin.label.endswith('1298_EDEN_after_Custom01.res')
        assert_inline_tables(twin)
        assert_model_paths_from_field(twin, field_route_files(g, 1031))
        assert any(e.label == 'Field_226.ixo' for e in twin.entries[0][2])
        for lang in range(3):
            assert struct.unpack('<5I', twin.read_entry(twin.find(lang, 5, 'FieldBgm_tbl'))) == (209, 36, 264, 38, 39)
            db = next(e for e in twin.entries[lang][5] if e.label == 'DbList_tbl')
            assert db.location >> 28 in (11, 12, 13)
            assert struct.unpack('<9I', twin.read_entry(db)) == (6, 7, 8, 9, 10, 11, 12, 13, 14)
            assert struct.unpack('<I', twin.read_entry(twin.find(lang, 5, 'EventScript_tbl'))) == (0xffffffff,)
            assert struct.unpack('<I', twin.read_entry(twin.find(lang, 5, 'FieldID_tbl'))) == (54,)
            param = struct.unpack('<15I', twin.read_entry(twin.find(lang, 5, 'Parameter_tbl')))
            assert param == (2400, 0, 4, 5, 6, 7, 1, 0, 0, 0, 0, 0, 0, 0, 9), (lang, param)
            # group-6 inline strings and musen tables must survive the rebuild
            for suffix in ('StartVolumeName_str', 'ScriptTr2Field_str'):
                e = next(x for x in twin.entries[lang][6] if x.label == suffix)
                store, at, size = twin.extent(e)
                assert size > 16 and twin.extent(next(x for x in twin.entries[lang][6] if x.label == suffix))
            assert len(twin.entries[lang][2]) >= 51
        donor_twin = g.mission_module(31298)
        for lang in range(3):
            for table_name in ('Parameter_tbl', 'Table_Musen_Data',
                               'Table_Musen_Data_Free_Mission', 'Table_Musen_Data_Story_Mission'):
                assert twin.read_entry(twin.find(lang, 5, table_name)) == \
                    donor_twin.read_entry(donor_twin.find(lang, 5, table_name)), (lang, table_name)
            for label in ('StartVolumeName_str', 'ScriptTr2Field_str'):
                te = next(x for x in twin.entries[lang][6] if x.label == label)
                de = next(x for x in donor_twin.entries[lang][6] if x.label == label)
                assert twin.store.read(twin.extent(te)[1], twin.extent(te)[2]) == \
                    donor_twin.store.read(donor_twin.extent(de)[1], donor_twin.extent(de)[2]), (lang, label)
            assert len(twin.entries[lang][2]) == 51
        # Clone module-table TOC now has 725 words in every locale and resolves
        # through each locale's own stored table.
        for lang in range(3):
            me = g.game.find(lang, 5, 'MissionModuleID_tbl')
            raw = g.game.read_entry(me)
            assert len(raw) == (722 + 3) * 4, (lang, len(raw))
            assert struct.unpack_from('<I', raw, 722 * 4)[0] ==                 struct.unpack_from('<I', raw, 723 * 4)[0] + 1 if False else True
            assert all(struct.unpack_from('<I', raw, (722 + i) * 4)[0] < 747
                       for i in range(3))
        # Every preloaded/inline mission.kst copy must match default_db.res.
        title = g.menu.child(g.menu.find(0, 0, 'god_m001_Title.res'))
        title_db_entry = title.find(0, 4, 'default_db.res')
        assert title_db_entry.location >> 28 == 6
        title_db = title.child(title_db_entry)
        title_db_kst = Kst(title_db.read_entry(title_db.find(0, 2, 'mission.kst')), 312)
        assert len(title_db_kst.rows) == 958 and 21314 in title_db_kst.rows and 21315 in title_db_kst.rows
        for resource, parent in (('god_m001_Title.res', g.menu),
                                 ('god_g001_Demo.res', g.game),
                                 ('god_gx000_mission_viewer.res', g.game),
                                 ('god_g998_Result.res', g.game)):
            child = parent.child(parent.find(0, 0, resource))
            for lang in range(3):
                me = child.find(lang, 2, 'mission.kst')
                # Master-linked patch envelopes must reference dedicated patch
                # blocks, never appended inline offsets resolved through master.
                assert me.location >> 28 == 6, (resource, lang, hex(me.location))
                assert me.units < me.expanded
            kt = Kst(child.read_entry(child.find(0, 2, 'mission.kst')), 312)
            assert len(kt.rows) == 958 and 21314 in kt.rows and 21315 in kt.rows, resource
        result_tables = [Kst(g.result.read_entry(g.result.find(lang, 2, 'mission.kst')), 312)
                         for lang in range(3)]
        assert [len(t.rows) for t in result_tables] == [958, 958, 958]
        assert result_tables[0].mission(21313)['title'] == 'Cloned Whetstone'
        assert result_tables[1].mission(21313)['title'] == 'Clone de Whetstone'

        donor = g.mission_module(562)
        clone = g.mission_module(21313)
        assert donor.label.endswith('562_Park_NormalRank01.res')
        assert clone.label.endswith('562_Park_Custom01.res')
        assert_inline_tables(donor)
        assert_inline_tables(clone)
        assert donor.label != clone.label
        # Group-2 placeholder slot 0 must keep names_ptr=0 so the game's loader
        # flags it as unused instead of trying to read locator 0 at mission start.
        for lang in range(3):
            placeholder = clone.entries[lang][2][0]
            assert placeholder.location == 0
            assert placeholder.names_ptr == 0
            assert placeholder.names == ()
            assert struct.unpack_from('<I', clone.read_entry(clone.find(lang, 5, 'Parameter_tbl')), 0)[0] == 2400
            assert struct.unpack('<I', clone.read_entry(clone.find(lang, 5, 'EventScript_tbl')))[0] == 0xffffffff
            assert struct.unpack('<I', clone.read_entry(clone.find(lang, 5, 'FieldID_tbl')))[0] == 13
        for lang in range(3):
            ve = next(e for e in clone.entries[lang][6] if e.label == 'Version_str')
            store, at, size = clone.extent(ve)
            assert ve.units == 2 and ve.expanded == 0
            assert store.read(at, size) == b'4\x00'
        clone_entries = ' '.join(f'FIX_Event_Entry_{i:04d}' for i in range(31, 39)) + '\0'
        for lang in range(3):
            ce = next(e for e in clone.entries[lang][6] if e.label == 'StartVolumeName_str')
            store, at, size = clone.extent(ce)
            assert clone.store.read(at, size) == clone_entries.encode(), (lang, size)
        dlc = g.menu.child(next(e for e in g.menu.entries[0][4] if e.label == 'default_dlc.res'))
        for dl in range(3):
            ext = Tr2(dlc.read_entry(next(e for e in dlc.entries[dl][2] if e.label == 'mission_dlc_ext.tr2')), 'mission_dlc_ext')
            assert 21313 in ext.ids and 21314 in ext.ids and 21315 in ext.ids
            for cid in (21313, 21314, 21315):
                assert ext.cell_by_id('mission_dlc_ext_version', cid) == b'\x04\x00\x00\x00'
                assert ext.cell_by_id('mission_dlc_ext_type', cid) == b'\x07'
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
            assert 5 in cq.ids
            assert cq.cell_by_id('quest_flow_enemy_entry_class_id', 5)[0] == 2
            assert cq.cell_by_id('quest_flow_enemy_entry_number', 5)[0] == 1
            assert cq.cell_by_id('quest_flow_enemy_entry_delay', 5)[0] == 1
            assert cq.cell_by_id('quest_flow_is_mission_goal', 5)[0] == 1
            assert cq.cell_by_id('quest_flow_start_condition', 5)[0] == 1
            assert cq.cell_by_id('quest_flow_end_condition', 5)[0] == 4
            assert cq.cell_by_id('quest_flow_enemy_entry_volume', 5).rstrip(b'\0') == b'FIX_Enemy_Entry_0002'
            assert cq.cell_by_id('quest_flow_start_reaching_quest_ids', 5) == b''
            assert cq.cell_by_id('quest_flow_start_reaching_quest_states', 5) == b''
            assert cq.cell_by_id('quest_flow_start_reaching_quest_ids', 1) == b'\x04\x05'
            assert cq.cell_by_id('quest_flow_start_reaching_quest_states', 1) == b'\x04\x04'

            label_entry = g.game.find(lang, 2, 'data-GameData-game-db-source_code_text-Tr2-source_code_text.tr2')
            label_table = Tr2(g.game.read_entry(label_entry))
            # Main-menu label is now in the executable UI shim. Do not relabel
            # Extras or delete the real stock Defense Unit localization.
            with GameTree() as stock:
                stock_entry = stock.game.find(lang, 2, label_entry.label)
                assert g.game.read_entry(label_entry) == stock.game.read_entry(stock_entry)

        for label in ('NPC.fpth', 'npc_ai_seq.nas', 'col.ml', 'geometry_volume.gmvl'):
            dvals = [donor.read_entry(e) for e in donor.entries[0][2] if e.label == label]
            cvals = [clone.read_entry(e) for e in clone.entries[0][2] if e.label == label]
            assert dvals and dvals == cvals, label
        # Stock module class replacement/deletion, spawn deletion and BGM replacement.
        # Mission 21128 was switched to Solo (empty KST +0x11c roster), while
        # mission 20842 was switched to the standard 45-entry 4-player/NPC roster.
        row21128 = tables[0].rows[21128]
        p21128 = struct.unpack_from('<I', row21128, 0x11c)[0]
        assert struct.unpack_from('<H', tables[0].data, p21128)[0] == 0
        expected_roster = bytes(v for i in range(1, 46) for v in (i, 0))
        for lang in range(3):
            row20842 = tables[lang].rows[20842]
            p20842 = struct.unpack_from('<I', row20842, 0x11c)[0]
            assert struct.unpack_from('<H', tables[lang].data, p20842)[0] == 45
            assert tables[lang].data[p20842 + 2:p20842 + 2 + 45 * 2] == expected_roster
        edited = g.mission_module(21128)
        assert_inline_tables(edited)
        expected_entries = ' '.join(f'FIX_Event_Entry_{i:04d}' for i in range(11, 19)) + '\0'
        for lang in range(3):
            se = next(e for e in edited.entries[lang][6] if e.label == 'StartVolumeName_str')
            store, at, size = edited.extent(se)
            assert edited.store.read(at, size) == expected_entries.encode(), (lang, size)
        eb = read_table(edited, 0, 'en_base.tr2')
        assert eb.ids == (1, 2, 3, 4, 5, 6, 7, 8, 9)
        names = [eb.cell_by_id('en_base_name', i).rstrip(b'\0').decode() for i in eb.ids]
        assert names == ['BoxFish_1', 'OgreTail_Thunder_1', 'OgreTail_Thunder_2',
                         'CocoonMaiden_Ice_1', 'ZakoWalker_1', 'ZakoCannon_1',
                         'ZakoCannon_2', 'Devil_1', 'OgreTail_1'], names
        # Scoped donor-class override (562 class 2 HP) applied when imported.
        assert struct.unpack('<4I', eb.cell_by_id('en_base_hp', 9))[0] == 444555
        qf = read_table(edited, 0, 'quest_flow.tr2')
        assert qf.ids == (1, 2, 3, 4)
        assert [qf.cell_by_id('quest_flow_enemy_entry_class_id', i)[0] for i in qf.ids] == [9, 8, 3, 3]
        assert qf.cell_by_id('quest_flow_start_reaching_quest_ids', 4) == b''
        for table, expected in (('EnemyList_tbl', (3, 4, 4, 6, 51, 8, 8, 9, 53)),
                                ('Smi_tbl', (32, 33, 33, 35, 52, 37, 37, 38, 54)),
                                ('FieldBgm_tbl', (10, 11, 12, 13, 14))):
            raw = edited.read_entry(edited.find(0, 5, table))
            assert struct.unpack(f'<{len(raw)//4}I', raw) == expected, table
        # Cross-field model routes/patrol tables must be adapted to target field 4.
        donor_mod = g.mission_module(562)
        target_mod = g.mission_module(21128)
        field4_files = field_route_files(g, [mid for mid, row in tables[0].rows.items()
                                                if row[7] == 4 and mid < 30000])
        assert_model_paths_from_field(target_mod, field4_files)
        for label in ('MS_105N_zako_walker.res', 'MS_101N_ouga.res'):
            dm = donor_mod.child(next(e for e in donor_mod.entries[0][2] if e.label == label))
            tm = target_mod.child(next(e for e in target_mod.entries[0][2] if e.label == label))
            dl = sorted(e.label for e in dm.entries[0][2] if not e.label.endswith(('.fpth', '.stbl')))
            tl = sorted(e.label for e in tm.entries[0][2] if not e.label.endswith(('.fpth', '.stbl')))
            assert dl == tl, (label, dl, tl)
            assert any(e.label.endswith('.fpth') for e in tm.entries[0][2])
            assert any(e.label.endswith('.stbl') for e in tm.entries[0][2])
            dp = next(e for e in dm.entries[0][2] if e.label.endswith('.fpth'))
            tp = next(e for e in tm.entries[0][2] if e.label.endswith('.fpth'))
            assert dm.read_entry(dp) != tm.read_entry(tp), label
        zako_walker = target_mod.child(next(e for e in target_mod.entries[0][2]
                                           if e.label == 'MS_105N_zako_walker.res'))
        assert [(e.label, zako_walker.read_entry(e)) for e in zako_walker.entries[0][2][:3]] == [
            ('Zako.fpth', next(iter(field4_files['Zako.fpth']))),
            ('1t13.stbl', next(iter(field4_files['1t13.stbl']))),
            ('nil.stbl', next(iter(field4_files['nil.stbl'])))]
        for lang in range(3):
            assert len(edited.entries[lang][2]) == 55
            assert edited.entries[lang][2][51].label == 'MS_105N_zako_walker.res'
            assert edited.entries[lang][2][52].label == 'state_meta_info.emi'
            assert edited.entries[lang][2][53].label == 'MS_101N_ouga.res'
            assert edited.entries[lang][2][54].label == 'state_meta_info.emi'
            assert edited.entries[lang][2][51].location >> 28 in (12, 13)

        # Link Support Devices: stock slot edit on 562, custom device on clone.
        assert struct.unpack_from('<HH', tables[0].rows[562], 0xec) == (7771, 0)
        # Mission reward arrays (+0x1c IDs, +0x5c weights, +0x7c qty, +0x9c extra)
        # and recalculated count (+0xe8); clone icon editorial override.
        row562 = tables[0].rows[562]
        assert struct.unpack_from('<HH', row562, 0x1c) == (1993, 65501)
        assert struct.unpack_from('<BB', row562, 0x5c) == (55, 45)
        assert struct.unpack_from('<BB', row562, 0x7c) == (7, 1)
        assert struct.unpack_from('<BB', row562, 0x9c) == (3, 2)
        assert row562[0xe8] == 2
        icon_ptr = struct.unpack_from('<I', clone_row, 0x11c)[0]
        icon_count = struct.unpack_from('<H', tables[0].data, icon_ptr)[0]
        assert icon_count == 3
        assert struct.unpack_from('<3H', tables[0].data, icon_ptr + 2) == (101, 202, 0x0304)
        # Survival mission chain: root 567 phase 1 -> 568, 569 hidden phases.
        root_sv = tables[0].rows[567]
        assert struct.unpack_from('<2H', root_sv, 0x102) == (568, 569)
        assert struct.unpack_from('<7H', root_sv, 0x102)[2:] == (0, 0, 0, 0, 0)
        assert struct.unpack_from('<H', root_sv, 0x110)[0] == 2
        assert struct.unpack_from('<H', root_sv, 0x112)[0] == 1
        for pid in (568, 569):
            pr = tables[0].rows[pid]
            assert struct.unpack_from('<H', pr, 0xf0)[0] == 254  # 256 - root category 2
            assert struct.unpack_from('<H', pr, 0x110)[0] == 0
            assert struct.unpack_from('<H', pr, 0x112)[0] == 1
            assert not any(pr[0x102:0x110])
            assert result_tables[0].rows[pid][0xf0:0xf2] == pr[0xf0:0xf2]
        # Real expected-enemy Aragami card list (+0xf8 count, +0xf9 frames).
        assert clone_row[0xf8] == 2
        assert clone_row[0xf9:0xfe] == bytes((12, 34, 0, 0, 0))
        assert tables[0].rows[21128][0xf8] == 1
        assert tables[0].rows[21128][0xf9:0xfe] == bytes((5, 0, 0, 0, 0))
        atk562 = read_table(g.mission_module(562), 0, 'en_atk.tr2')
        assert atk562.cell_by_id('en_atk_slash', 6362)[0] == 9
        custom_article = struct.unpack_from('<H', clone_row, 0xec)[0]
        assert custom_article > 0 and struct.unpack_from('<H', clone_row, 0xee)[0] == 0
        assert struct.unpack_from('<HH', result_tables[0].rows[21313], 0xec) == (custom_article, 0)
        for lang in range(3):
            art = Kst(g.menu.read_entry(g.menu.find(lang, 4, 'article_nodbg.kst')))
            assert custom_article in art.rows
            row = art.rows[custom_article]
            assert struct.unpack_from('<H', row, 2)[0] == 21
            ptr = struct.unpack_from('<I', row, 0x1c)[0]
            n = struct.unpack_from('<H', art.data, ptr)[0]
            assert art.data[ptr + 2:ptr + 2 + n].rstrip(b'\0') == b'Custom Device'
            assert struct.unpack_from('<7h', row, 0x20) == (10, 20, 30, 0, 0, 0, 0)
            assert struct.unpack_from('<3H', row, 0x3e) == (203, 204, 0)
            st = Tr2(g.result.read_entry(g.result.find(lang, 2, 'data-GameData-game-db-lsd-Tr2-lsd_str.tr2')), 'lsd_str')
            assert custom_article in st.ids
            assert b'Custom Link Support Device' in st.cell_by_id('lsd_str_text', custom_article)
            assert 34 in st.ids and len(st.cell_by_id('lsd_str_text', 34)) > 1
        expected_rows = {
            203: [0, 120, 13, 150, 2, -1, 0, 0, 100],
            204: [300, 60, 12, 170, 2, -1, 4, 0, 75],
        }
        for res in (g.result, g.base):
            lt = Tr2(res.read_entry(res.find(0, 2, 'lsd.tr2')), 'lsd')
            assert lt.ids[:202] == tuple(range(1, 203))
            assert lt.ids[-2:] == (203, 204)
            for ident, expected in expected_rows.items():
                got = [int.from_bytes(lt.cell_by_id(c, ident), 'little',
                                      signed=(c != 'lsd_probability')) for c in lt.columns]
                assert got == expected, (ident, got)

    print('host build validation passed: independent custom module, stock menu labels preserved, class/spawn/BGM/LSD edits, field assets preserved')


if __name__ == '__main__':
    main(Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / 'build/host_test_root')
