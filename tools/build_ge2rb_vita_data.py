#!/usr/bin/env python3
"""Build compact read-only runtime data for the GE2RB Vita Mission Editor.

Only bounded reads are performed against the installed PCSE00789 tree. Outputs:
  catalog.vcat   - 955 missions with 3 locales, icons, map, and survival chain fields
  maps.vmap      - 30 linear 384x96 P8 wallpapers + field->picture map
  resources.vdb  - 307 external nus3bank BGM entries + 49 mission_bgm sets
  controls.vbtn  - six Trg_ button textures
  icons.vdb      - 97 Aragami mission-info cards (96x44) from AvatarCard_Aragami.gxt
  game-font.pgf  - game PGF when present
"""
import argparse
import hashlib
import struct
import zlib
from pathlib import Path

from ge2rb_game import GameTree
from ge2rb_kst import Kst
from ge2rb_tr2 import Tr2


# get_mission_graph_index() switch in missionorder.self.elf (FUN_81019e26)
FIELD_PICTURES = [-1] * 72
for _k, _v in {
    1:2, 3:1, 4:0, 5:3, 6:4, 7:5, 8:6, 9:6, 10:7, 0xb:8,
    0xd:9, 0xe:10, 0xf:11, 0x10:12, 0x11:12, 0x12:14, 0x13:13, 0x14:12,
    0x1d:15, 0x1e:15, 0x1f:16, 0x20:16, 0x21:16, 0x22:16,
    0x23:17, 0x24:17, 0x25:18, 0x26:19, 0x27:19, 0x28:19, 0x29:19,
    0x2a:19, 0x2b:19, 0x2c:20, 0x2d:21, 0x2e:21, 0x2f:21, 0x30:21,
    0x31:21, 0x32:21, 0x33:21, 0x34:22, 0x35:23, 0x36:24, 0x37:25,
    0x38:25, 0x39:25, 0x3a:25, 0x3b:25, 0x3c:26, 0x3d:26, 0x3e:26,
    0x3f:26, 0x40:27, 0x41:27, 0x42:27, 0x43:27, 0x44:28, 0x45:28,
    0x46:28, 0x47:29,
}.items():
    FIELD_PICTURES[_k] = _v

CAPS = (64, 800, 80, 80, 80)  # title, description, field, objective, context
STR_OFFSETS = (0x124, 0x128, 0x12c, 0x130, 0x134)


def fnv(data):
    value = 2166136261
    for byte in data:
        value = ((value ^ byte) * 16777619) & 0xffffffff
    return value


def truncate_utf8(text, limit):
    raw = text.encode('utf-8')
    if len(raw) < limit:
        return raw
    raw = raw[:limit - 1]
    while raw and (raw[-1] & 0xc0) == 0x80:
        raw = raw[:-1]
    return raw


def read_text(table, row, offset, capacity):
    return table.text(row, offset, capacity)


def build_catalog(game, output):
    tables = [Kst(game.db.read_entry(game.db.find(lang, 2, 'mission.kst')), 312)
              for lang in range(game.db.lang_count)]
    if len(tables) != 3:
        raise ValueError('expected 3 stored mission locales')
    records = bytearray()
    pool = bytearray()
    # A previous in-game/editor build can leave custom clone rows in the live
    # KST (type 2 / variant 4 / category 7). Never expose those as stock
    # catalog missions; the editor loads saved clones from project.bin.
    def custom_clone_row(row):
        return row[4] == 2 and row[5] == 4 and int.from_bytes(row[0xf0:0xf2], 'little') == 7
    ids = sorted(ident for ident, row in tables[0].rows.items()
                 if not (ident >= 30000 and custom_clone_row(row)))
    base_record = 32
    record_size = 220
    for ident in ids:
        row0 = tables[0].rows[ident]
        time = int.from_bytes(row0[2:4], 'little')
        # Mission Order sort/order index lives at mission.kst +0xe2.
        order = int.from_bytes(row0[0xe2:0xe4], 'little')
        typ, variant, rank, field = row0[4], row0[5], row0[6], row0[7]
        # Expected-enemy cards are the 1..5 byte frame indices at +0xf9;
        # frame 96 in AvatarCard_Aragami.gxt is the stock UNKNOWN placeholder.
        n_icons = min(5, row0[0xf8])
        icons = list(row0[0xf9:0xf9 + n_icons])
        icons += [0] * (64 - n_icons)
        picture = FIELD_PICTURES[field] if field < len(FIELD_PICTURES) else -1
        raw_category = int.from_bytes(row0[0xf0:0xf2], 'little')
        category = raw_category if 1 <= raw_category <= 15 else 0
        chain_count = min(7, int.from_bytes(row0[0x110:0x112], 'little'))
        survival_flag = row0[0x112]
        chain = list(struct.unpack_from('<7H', row0, 0x102))
        offs = [0] * 15
        for lang in range(3):
            row = tables[lang].rows[ident]
            for k, (off, cap) in enumerate(zip(STR_OFFSETS, CAPS)):
                text = read_text(tables[lang], row, off, cap)
                raw = truncate_utf8(text, cap)
                offs[lang * 5 + k] = base_record + record_size * len(ids) + len(pool)
                pool.extend(raw + b'\0')
        rec = struct.pack('<HHHHBBBBhBB64H7HBB', ident, time, order, ident % 10000,
                          typ, variant, rank, field, picture, n_icons, category,
                          *icons, *chain, chain_count, survival_flag)
        rec += struct.pack('<15I', *offs)
        if len(rec) != record_size:
            raise AssertionError(len(rec))
        records += rec
    payload = bytes(records + pool)
    header = struct.pack('<8s6I', b'GE2RBC03', 3, len(ids), 3, record_size, len(payload), fnv(payload))
    content = header + payload
    output.parent.mkdir(parents=True, exist_ok=True)
    if not output.exists() or output.read_bytes() != content:
        output.write_bytes(content)
    print(f'catalog.vcat: {len(ids)} missions, {len(content)} bytes -> {output}')


def decode_wallpaper_gxt(raw):
    magic, ver, count, start, size, p5, p6, p7 = struct.unpack_from('<8I', raw, 0)
    if magic != 0x545847 or ver != 0x10000003:
        raise ValueError('unsupported GXT wallpaper')
    palettes = start + size - p6 * 1024
    atlas = bytearray(2048 * 1024 * 4)
    cols = 4
    for index in range(count):
        at, length, palette, flags, layout, fmt, dims, mip = struct.unpack_from('<8I', raw, 32 + index * 32)
        w, h = dims & 0xffff, dims >> 16
        if w != 384 or h != 96 or length != w * h or fmt != 0x95001000:
            raise ValueError(f'unexpected wallpaper {index}: {w}x{h} len={length} fmt={fmt:#x}')
        colors = raw[palettes + palette * 1024:palettes + (palette + 1) * 1024]
        data = raw[at:at + length]
        bx = (index % cols) * 384
        by = (index // cols) * 96
        for y in range(96):
            src = data[y * 384:(y + 1) * 384]
            dest_row = ((by + y) * 2048 + bx) * 4
            for x, idx in enumerate(src):
                b, g, r, a = colors[idx * 4:idx * 4 + 4]
                atlas[dest_row + x * 4:dest_row + x * 4 + 4] = bytes((r, g, b, a if a else 255))
    return bytes(atlas)


def build_maps(game, output):
    mo = game.base.child(game.base.find(0, 2, 'MissionOrder.res'))
    entry = next(e for e in mo.entries[0][2] if e.label == 'Base_Mission_Wallpaper.gxt')
    raw = mo.read_entry(entry)
    atlas = decode_wallpaper_gxt(raw)
    field_map = struct.pack('<72h', *FIELD_PICTURES)
    payload = field_map + atlas
    header = struct.pack('<8s8I', b'GE2RBM01', 384, 96, 30, 4, 8, 72, 2048, 1024)
    content = header + struct.pack('<I', fnv(payload)) + payload
    if not output.exists() or output.read_bytes() != content:
        output.write_bytes(content)
    print(f'maps.vmap: 30 wallpapers 384x96, {len(content)} bytes -> {output}')
    return raw


def decode_button_gxt(data):
    if len(data) != 640 or struct.unpack_from('<8I', data)[:7] != (
            0x545847, 0x10000003, 1, 64, 576, 1, 0):
        raise ValueError('unsupported Trg_ button GXT')
    at, size, palette, flags, layout, fmt, dimensions, mip = struct.unpack_from('<8I', data, 32)
    if (at, size, palette, flags, layout, fmt, dimensions, mip) != (
            64, 512, 0, 0, 0, 0x94001000, 0x00200020, 1):
        raise ValueError('unsupported Trg_ button format')
    rgba = bytearray(32 * 32 * 4)
    colors = data[at + size:at + size + 64]
    for y in range(32):
        for x in range(32):
            address = sum(((y >> bit) & 1) << (2 * bit) |
                          ((x >> bit) & 1) << (2 * bit + 1) for bit in range(5))
            which = (data[at + address // 2] >> (4 * (address & 1))) & 15
            b, g, r, a = colors[which * 4:which * 4 + 4]
            pos = (y * 32 + x) * 4
            rgba[pos:pos + 4] = bytes((r, g, b, a))
    return bytes(rgba)


def build_controls(game, output):
    mo = game.base.child(game.base.find(0, 2, 'MissionOrder.res'))
    buttons = bytearray(256 * 32 * 4)
    names = ('Trg_Circle.gxt', 'Trg_Cross.gxt', 'Trg_Triangle.gxt',
             'Trg_Square.gxt', 'Trg_Select.gxt', 'Trg_Select.gxt')
    by_name = {e.label: e for e in mo.entries[0][2]}
    for i, name in enumerate(names):
        entry = by_name[name]
        icon = decode_button_gxt(mo.read_entry(entry))
        for y in range(32):
            buttons[(y * 256 + i * 32) * 4:(y * 256 + i * 32 + 32) * 4] = icon[y * 128:(y + 1) * 128]
    blob = struct.pack('<8s4I', b'GE2BTN02', 6, 32, 32, fnv(buttons)) + bytes(buttons)
    if not output.exists() or output.read_bytes() != blob:
        output.write_bytes(blob)
    print(f'controls.vbtn: 6 buttons -> {output}')


def audio_loop_info(root, relative):
    """Return (loop_start_sample, loop_end_sample) from the embedded RIFF smpl chunk."""
    try:
        path = root / relative
        data = path.read_bytes()
    except Exception:
        return (0, 0)
    at = 0
    while True:
        i = data.find(b'RIFF', at)
        if i < 0:
            return (0, 0)
        if i + 12 <= len(data) and data[i + 8:i + 12] == b'WAVE':
            total = struct.unpack_from('<I', data, i + 4)[0] + 8
            if total >= 64 and i + total <= len(data):
                p = i + 12
                while p + 8 <= i + total:
                    cid = data[p:p + 4]
                    sz = struct.unpack_from('<I', data, p + 4)[0]
                    if p + 8 + sz > i + total:
                        break
                    if cid == b'smpl' and sz >= 36 + 24:
                        _m, _p, _sp, _mu, _pf, _sf, _so, loops, _sd = struct.unpack_from('<9I', data, p + 8)
                        if loops:
                            _cue, _type, start, end, _frac, _play = struct.unpack_from('<6I', data, p + 8 + 36)
                            if end > start:
                                return (start, end)
                    if cid == b'data':
                        break
                    p += 8 + sz + (sz & 1)
        at = i + 4
    return (0, 0)


def build_audio(game, output):
    sysres = game.system
    raw = sysres.read_entry(sysres.find(0, 5, 'GameBgm_tbl'))
    slots = struct.unpack(f'<{len(raw)//4}I', raw)
    group4 = sysres.entries[0][4]
    entries = []
    for slot in slots:
        if slot >= len(group4):
            raise ValueError(f'GameBgm_tbl slot {slot} outside group 4')
        entry = group4[slot]
        path = ''
        for part in entry.names:
            if part.startswith('PATH='):
                path = part[5:]
        if not path.lower().endswith(('.nus3bank', '.at9')):
            raise ValueError(f'BGM slot {slot} is not external audio: {entry.names}')
        filename = path.rsplit('/', 1)[-1]
        if filename.lower().endswith('.nus3bank'):
            label = filename[:-9]
        elif filename.lower().endswith('.at9'):
            label = filename[:-4]
        else:
            label = filename
        name = entry.label[:63]
        loop_start, loop_end = audio_loop_info(game.root, path)
        entries.append((name, label[:63], path, loop_start, loop_end))
    bgm = bytearray()
    for name, label, path, loop_start, loop_end in entries:
        bgm += name.encode().ljust(64, b'\0') + label.encode().ljust(64, b'\0') + path.encode().ljust(96, b'\0')
        bgm += struct.pack('<II', loop_start, loop_end)
    raw = game.db.read_entry(game.db.find(0, 2, 'data-GameData-g999_Base-db-mission-Tr2-mission_bgm.tr2'))
    table = Tr2(raw)
    sets = bytearray()
    for row, ident in enumerate(table.ids):
        name_cell = table.cell('mission_bgm_name', row)
        progress = struct.unpack('<h', table.cell('mission_bgm_anagura_progress', row))[0]
        tracks_cell = table.cell('mission_bgm_resource_id', row)
        name = name_cell.rstrip(b'\0').decode('utf-8')
        if len(name) >= 96 or len(tracks_cell) != 10:
            raise ValueError(f'unsupported mission_bgm row {ident}')
        tracks = struct.unpack('<5h', tracks_cell)
        if any(t < -1 or t >= len(entries) for t in tracks):
            raise ValueError(f'mission_bgm row {ident} invalid track {tracks}')
        sets += struct.pack('<Ih2x5h2x', ident, progress, *tracks)
        sets += name.encode().ljust(96, b'\0')
    payload = bytes(bgm + sets)
    header = struct.pack('<8s6I', b'GE2RBA02', 2, len(entries), len(table.ids), 0, 0, fnv(payload))
    content = header + payload
    if not output.exists() or output.read_bytes() != content:
        output.write_bytes(content)
    print(f'resources.vdb: {len(entries)} BGM entries ({sum(1 for e in entries if e[3])} looped), {len(table.ids)} song sets -> {output}')


def build_pgf(game, output):
    for res in (game.system, game.base, game.game):
        for gi in range(8):
            for entry in res.entries[0][gi]:
                if entry.label.lower().endswith('.pgf'):
                    raw = res.read_entry(entry)
                    if raw[:4] == b'PGF0':
                        output.parent.mkdir(parents=True, exist_ok=True)
                        if not output.exists() or output.read_bytes() != raw:
                            output.write_bytes(raw)
                        print(f'game-font.pgf: {entry.label} {len(raw)} bytes')
                        return
    print('game-font.pgf: none found (system PVF fallback)')



def build_enemies(game, output):
    """Enemy database from every game module's localized en_base (locale 0)."""
    tables = Kst(game.db.read_entry(game.db.find(0, 2, 'mission.kst')), 312)
    prefix_mission = {}
    prefix_field = {}
    for ident in sorted(tables.rows):
        row = tables.rows[ident]
        if ident >= 30000 and row[4] == 2 and row[5] == 4 and int.from_bytes(row[0xf0:0xf2], 'little') == 7:
            continue
        pref = ident % 10000
        if pref not in prefix_mission:
            prefix_mission[pref] = ident
            prefix_field[pref] = tables.rows[ident][7]
    modules = game.game.entries[0][0]
    records = bytearray()
    for entry in modules:
        if not entry.label or not entry.label[0].isdigit():
            continue
        if '_Custom' in entry.label:
            continue
        prefix = int(entry.label.split('_', 1)[0])
        if prefix not in prefix_mission:
            continue
        try:
            archive = game.game.child(entry)
            row_entry = next(e for e in archive.entries[0][2] if e.label.endswith('en_base.tr2'))
            raw = archive.read_entry(row_entry)
            table = Tr2(raw)
            cols = {name: i for i, name in enumerate(table.column_list)}
            def cell(col, row):
                return table.cell(table.column_list[col], row)
            def text(col, row):
                return cell(col, row).rstrip(b'\0').decode('utf-8', 'replace')
            name_c, res_c, disp_c = cols['en_base_name'], cols['en_base_res_name'], cols['en_base_display_name']
            limit_c, hp_c = cols['en_base_entry_limit'], cols['en_base_hp']
            fam_c, genus_c = cols['en_base_family_id'], cols['en_base_genus_id']
            donor = prefix_mission[prefix]
            field = prefix_field[prefix]
            for r, cid in enumerate(table.ids):
                behavior = text(name_c, r).encode()[:39]
                model = text(res_c, r).encode()[:47]
                display = text(disp_c, r).encode()[:63]
                limit = cell(limit_c, r)[0] if cell(limit_c, r) else 0
                family = cell(fam_c, r)[0] if cell(fam_c, r) else 0
                genus = cell(genus_c, r)[0] if cell(genus_c, r) else 0
                hp_cell = cell(hp_c, r)
                hp = struct.unpack('<4I', hp_cell) if len(hp_cell) >= 16 else (0, 0, 0, 0)
                records += struct.pack('<HHBBBBBB4I40s64s48s2x', donor, cid, field, family, genus, limit, 0, 0,
                                       *hp, behavior, display, model)
        except Exception:
            continue
    payload = bytes(records)
    header = struct.pack('<8s4I', b'GE2RBE01', 1, len(payload) // 180, 180, fnv(payload))
    content = header + payload
    if not output.exists() or output.read_bytes() != content:
        output.write_bytes(content)
    print(f'enemies.vdb: {len(payload)//180} enemy classes from {len(prefix_mission)} modules -> {output}')



def build_enemy_icons(game, output):
    """Extract the 97 stock Aragami icon cards used by Mission Order info."""
    res = game.base
    entry = next(e for e in res.entries[0][2] if e.label == 'AvatarCard_Aragami.gxt')
    raw = res.read_entry(entry)
    magic, version, count, start, size, p5, p6, p7 = struct.unpack_from('<8I', raw, 0)
    if magic != 0x545847 or version != 0x10000003 or count != 97 or p5 != 1 or p6 != 87:
        raise ValueError('unsupported AvatarCard_Aragami.gxt layout')
    tw, th = 96, 44
    cols = 10
    rows = (count + cols - 1) // cols
    aw, ah = 1024, 512
    palette_base = len(raw) - p6 * 1024
    atlas = bytearray(aw * ah * 4)
    for i in range(count):
        at, length, pal_idx, flags, layout, fmt, dims, mip = struct.unpack_from('<8I', raw, 32 + i * 32)
        if (dims & 0xffff, dims >> 16) != (tw, th) or pal_idx >= p6 or at < start or at + length > palette_base:
            raise ValueError(f'unsupported Aragami icon {i}')
        pal = raw[palette_base + pal_idx * 1024:palette_base + (pal_idx + 1) * 1024]
        pixels = raw[at:at + length]
        cx, cy = (i % cols) * tw, (i // cols) * th
        if length == tw * th:
            for y in range(th):
                for x in range(tw):
                    v = pixels[y * tw + x]
                    b, g, r, a = pal[v * 4:v * 4 + 4]
                    pos = ((cy + y) * aw + cx + x) * 4
                    atlas[pos:pos + 4] = bytes((r, g, b, a))
        elif length == tw * th // 2:
            for y in range(th):
                for x in range(tw):
                    b0 = pixels[(y * tw + x) // 2]
                    v = (b0 & 15) if (x & 1) == 0 else (b0 >> 4)
                    b, g, r, a = pal[v * 4:v * 4 + 4]
                    pos = ((cy + y) * aw + cx + x) * 4
                    atlas[pos:pos + 4] = bytes((r, g, b, a))
        else:
            raise ValueError(f'unsupported Aragami icon size {length} for {i}')
    payload = bytes(atlas)
    header = struct.pack('<8s8I', b'GE2ICN01', 1, count, tw, th, cols, aw, ah, fnv(payload))
    content = header + payload
    if not output.exists() or output.read_bytes() != content:
        output.write_bytes(content)
    print(f'icons.vdb: {count} Aragami cards {tw}x{th} in {aw}x{ah} atlas -> {output}')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--input-root', type=Path, default=Path('/storage/emulated/0/Vita3K/ux0/app/PCSE00789'))
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    out = args.output
    out.mkdir(parents=True, exist_ok=True)
    with GameTree(args.input_root) as game:
        build_catalog(game, out / 'catalog.vcat')
        build_maps(game, out / 'maps.vmap')
        build_controls(game, out / 'controls.vbtn')
        build_audio(game, out / 'resources.vdb')
        build_enemies(game, out / 'enemies.vdb')
        build_enemy_icons(game, out / 'icons.vdb')
        build_pgf(game, out / 'game-font.pgf')


if __name__ == '__main__':
    main()
