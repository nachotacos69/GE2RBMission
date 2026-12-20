#!/usr/bin/env python3
"""Open the active PCSE00789 game resource chain read-only."""
from pathlib import Path
import struct
from vita_res import Res, Store
from vita_paths import game_root


class GameTree:
    def __init__(self, root=None, update=True):
        self.root = Path(root or game_root())
        self.streams = {}
        self.stores = {}
        for tag, name in ((4, 'package.rdp'), (5, 'data.rdp'), (6, 'patch.rdp')):
            path = self.root / name
            if path.exists():
                stream = path.open('rb')
                self.streams[tag] = stream
                self.stores[tag] = Store(name, path, stream, path.stat().st_size)
        system_name = 'system_update.res' if update else 'system.res'
        path = self.root / system_name
        stream = path.open('rb')
        self.streams[0] = stream
        self.stores[0] = Store(system_name, path, stream, path.stat().st_size)
        self.system = Res(self.stores, self.stores[0], 0, path.stat().st_size, system_name)
        self.menu = self.system.child(self.system.find(0, 0, 'god_menu.res'))
        self.game = self.menu.child(self.menu.find(0, 0, 'god_game.res'))
        self.base = self.game.child(self.game.find(0, 0, 'god_g999_Base.res'))
        self.db = self.base.child(self.base.find(0, 4, 'default_db.res'))
        self.field = self.game.child(self.game.find(0, 0, 'god_g000_Field.res'))
        self.result = self.game.child(self.game.find(0, 0, 'god_g998_Result.res'))

    def mission_module(self, mission_id, lang=0):
        # PCSE00789 resolves the module through mission.kst row +0xe0 into
        # god_game.res group-5 MissionModuleID_tbl, whose word is the group-0
        # module archive slot. Custom clones therefore need independent slots.
        if not hasattr(self, '_mission_rows'):
            from ge2rb_kst import Kst
            self._mission_tables = [Kst(self.db.read_entry(self.db.find(l, 2, 'mission.kst')), 312)
                                    for l in range(self.db.lang_count)]
            self._mission_rows = self._mission_tables[0].rows
        row = self._mission_rows.get(mission_id)
        if row is None:
            raise ValueError(f'mission {mission_id} not found in mission.kst')
        index = struct.unpack_from('<H', row, 0xe0)[0]
        raw = self.game.read_entry(self.game.find(lang, 5, 'MissionModuleID_tbl'))
        if index * 4 + 4 > len(raw):
            raise ValueError(f'mission {mission_id}: module index {index} out of range')
        slot = struct.unpack_from('<I', raw, index * 4)[0]
        entries = self.game.entries[lang][0]
        if slot >= len(entries):
            raise ValueError(f'mission {mission_id}: module slot {slot} out of range')
        return self.game.child(entries[slot])

    def close(self):
        for stream in self.streams.values():
            stream.close()

    def __enter__(self):
        return self

    def __exit__(self, *args):
        self.close()
