#!/usr/bin/env python3
"""Read PCSE00789 mission KST rows and module resources for every stored language."""
import argparse
import json
from pathlib import Path

from ge2rb_game import GameTree
from ge2rb_kst import Kst
from ge2rb_tr2 import Tr2
from vita_paths import game_root


def mission_summary(game, tables, ident):
    out = {'id': ident, 'languages': []}
    row0 = tables[0].rows.get(ident)
    if row0 is None:
        raise KeyError(f'mission {ident} not found')
    for lang, table in enumerate(tables):
        row = table.rows[ident]
        icons = table.variable(row, 0x11c, 2, 4096)
        icon_ids = list(__import__('struct').unpack(f'<{len(icons)//2}H', icons)) if len(icons) % 2 == 0 else []
        out['languages'].append({
            'index': lang,
            'title': table.text(row, 0x124, 256),
            'description': table.text(row, 0x128, 1024),
            'field_label': table.text(row, 0x12c, 256),
            'objective_label': table.text(row, 0x130, 256),
            'context_label': table.text(row, 0x134, 256),
            'enemy_icon_ids': icon_ids,
            'raw_row_sha256_prefix': __import__('hashlib').sha256(row).hexdigest()[:16],
        })
    return out


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('mission', nargs='?', type=int, help='mission ID')
    parser.add_argument('--list', action='store_true', help='list readable mission IDs')
    parser.add_argument('--root', type=Path, default=game_root())
    args = parser.parse_args()
    with GameTree(args.root) as game:
        tables = [Kst(game.db.read_entry(game.db.find(lang, 2, 'mission.kst')))
                  for lang in range(game.db.lang_count)]
        if args.list:
            print(json.dumps(sorted(tables[0].rows), indent=0))
            return
        if args.mission is None:
            print(f'{game.db.lang_count} languages, {len(tables[0].rows)} mission rows, '
                  f'stride {tables[0].stride}')
            for ident in sorted(tables[0].rows)[:8]:
                print(ident, tables[0].mission(ident)['title'])
            return
        print(json.dumps(mission_summary(game, tables, args.mission), ensure_ascii=False, indent=2))


if __name__ == '__main__':
    main()
