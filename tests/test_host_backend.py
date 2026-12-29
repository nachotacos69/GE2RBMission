#!/usr/bin/env python3
"""Compile and validate the real backend against local read-only game inputs."""
import argparse
import hashlib
import struct
import subprocess
import sys
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / 'src/PSVITA'
sys.path.insert(0, str(ROOT / 'tools'))
from ge2rb_game import GameTree
from ge2rb_kst import Kst
from ge2rb_tr2 import Tr2
from vita_paths import game_root


def validate_project(output, packed):
    count, raw_size, packed_size = struct.unpack_from('<III', packed, 12)
    raw = zlib.decompress(packed[24:]) if count else b''
    assert len(raw) == raw_size == count * 43108 and len(packed) == packed_size + 24
    records = [raw[i * 43108:(i + 1) * 43108] for i in range(count)]
    clones = {struct.unpack_from('<H', record)[0] for record in records if record[4]}
    with GameTree() as stock, GameTree(output) as built:
        stock_dlc = stock.menu.child(stock.menu.find(0, 4, 'default_dlc.res'))
        built_dlc = built.menu.child(built.menu.find(0, 4, 'default_dlc.res'))
        for lang in range(3):
            before = Kst(stock.db.read_entry(stock.db.find(lang, 2, 'mission.kst')), 312)
            after = Kst(built.db.read_entry(built.db.find(lang, 2, 'mission.kst')), 312)
            assert set(after.rows) == set(before.rows) | clones
            for record in records:
                ident, donor = struct.unpack_from('<HH', record)
                row = after.rows[ident]
                for field, offset in enumerate((0x124, 0x128, 0x12c, 0x130, 0x134)):
                    start = 18 + (lang * 5 + field) * 800
                    expected = record[start:start + 800].split(b'\0', 1)[0].decode()
                    assert after.text(row, offset) == expected, (ident, lang, field)
                module = built.mission_module(ident, lang)
                assert module.table_count == 3
                if ident in clones:
                    assert row[4] == 2 and row[5] == 4
                    assert '_Custom' in module.label
                    assert module.label != stock.mission_module(donor, lang).label
            before_ext = Tr2(stock_dlc.read_entry(stock_dlc.find(lang, 2, 'mission_dlc_ext.tr2')))
            after_ext = Tr2(built_dlc.read_entry(built_dlc.find(lang, 2, 'mission_dlc_ext.tr2')))
            assert set(after_ext.ids) == set(before_ext.ids) | clones
            for ident in before_ext.ids:
                for column in before_ext.column_list:
                    assert before_ext.cell_by_id(column, ident) == after_ext.cell_by_id(column, ident)
            for ident in clones:
                assert after_ext.cell_by_id('mission_dlc_ext_version', ident) == b'\x04\0\0\0'
                assert after_ext.cell_by_id('mission_dlc_ext_type', ident) == b'\x07'
        titles = [Kst(built.db.read_entry(built.db.find(0, 2, 'mission.kst')), 312)
                  .mission(ident)['title'] for ident in sorted(clones)]
    print(f'Supplied project output: all 3 locales, {len(clones)} isolated clone modules, '
           f'text/row/DLC identities verified; titles={titles}')


def build_backend(output, project=None, input_root=None):
    output.mkdir(parents=True, exist_ok=True)
    # Read-only access to stock package extents; never copy the multi-GiB file.
    package = output / 'package.rdp'
    source_package = Path(game_root()) / 'package.rdp'
    if package.exists() or package.is_symlink():
        assert package.samefile(source_package), 'unexpected existing package fixture'
    else:
        package.symlink_to(source_package)
    exe = ROOT / ('build/host-project-rebuild-test' if input_root else
                  'build/host-project-test' if project else 'build/host-rb-test')
    subprocess.run(['cc', '-std=gnu11', '-O2', '-g', '-Wall', '-Wextra',
        '-Wno-unused-function', '-Wno-unused-parameter',
        f'-DPATCH_OUTPUT_DIR="{output}"', '-I', str(SRC),
        *([f'-DGAME_DATA_ROOT="{input_root}"'] if input_root else []),
        str(ROOT / ('tests/host_project_test.c' if project else 'tests/host_rb_test.c')),
        *(str(SRC / f) for f in ('rb_game.c', 'rb_format.c', 'game_data.c',
            'enemy_db.c', 'project_format.c', 'vendor/miniz/miniz.c', 'vendor/miniz/miniz_tdef.c',
            'vendor/miniz/miniz_tinfl.c')),
        '-lm', '-o', str(exe)], check=True)
    subprocess.run([str(exe), *([str(project)] if project else [])], cwd=ROOT, check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--project', type=Path, help='read-only format-09 fixture; also rebuild from its generated output')
    args = parser.parse_args()
    project = args.project.resolve() if args.project else None
    packed = project.read_bytes() if project else None
    output = ROOT / ('build/host_project_root' if project else 'build/host_test_root')
    build_backend(output, project)
    if project:
        validate_project(output, packed)
        rebuilt = ROOT / 'build/host_project_rebuild_root'
        build_backend(rebuilt, project, input_root=output)
        validate_project(rebuilt, packed)
        with GameTree(output) as first, GameTree(rebuilt) as second:
            for lang in range(3):
                assert (first.db.read_entry(first.db.find(lang, 2, 'mission.kst')) ==
                        second.db.read_entry(second.db.find(lang, 2, 'mission.kst'))), lang
                assert (first.game.read_entry(first.game.find(lang, 5, 'MissionModuleID_tbl')) ==
                        second.game.read_entry(second.game.find(lang, 5, 'MissionModuleID_tbl'))), lang
                first_dlc = first.menu.child(first.menu.find(0, 4, 'default_dlc.res'))
                second_dlc = second.menu.child(second.menu.find(0, 4, 'default_dlc.res'))
                assert (first_dlc.read_entry(first_dlc.find(lang, 2, 'mission_dlc_ext.tr2')) ==
                        second_dlc.read_entry(second_dlc.find(lang, 2, 'mission_dlc_ext.tr2'))), lang
        print('Rebuild from generated input: byte-identical KST/DLC tables and stable module bindings in all 3 locales')
        assert hashlib.sha256(project.read_bytes()).digest() == hashlib.sha256(packed).digest()
    else:
        subprocess.run([sys.executable, '-B', str(ROOT / 'tests/host_validate.py'), str(output)],
                       cwd=ROOT, check=True)


if __name__ == '__main__':
    main()
