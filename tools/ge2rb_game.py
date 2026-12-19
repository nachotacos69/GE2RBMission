#!/usr/bin/env python3
"""Open the active PCSE00789 game resource chain read-only."""
from pathlib import Path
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
        # Mission module archives are named <mission_id % 10000>_<map>_<rank>.res
        # (higher mission ID digits select the expansion/DLC mission slot).
        prefix = f'{mission_id % 10000}_'
        hits = [e for e in self.game.entries[lang][0] if e.label.startswith(prefix)]
        if len(hits) != 1:
            raise ValueError(f'mission {mission_id}: expected one module archive, got {len(hits)}')
        return self.game.child(hits[0])

    def close(self):
        for stream in self.streams.values():
            stream.close()

    def __enter__(self):
        return self

    def __exit__(self, *args):
        self.close()
