#!/usr/bin/env python3
"""Read-only PS Vita RAGE BURST multi-language Pres/.res directories."""
from dataclasses import dataclass
from pathlib import Path
import struct

from blz4 import decode as blz4_decode, is_blz4


def u32(data, at):
    return struct.unpack_from('<I', data, at)[0]


@dataclass
class Store:
    name: str
    path: Path
    stream: object
    size: int

    def read(self, offset, size):
        if offset < 0 or size < 0 or offset + size > self.size:
            raise ValueError(f'{self.name}: range {offset:#x}+{size:#x} exceeds {self.size:#x}')
        self.stream.seek(offset)
        data = self.stream.read(size)
        if len(data) != size:
            raise ValueError(f'{self.name}: short read at {offset:#x}')
        return data


@dataclass
class Entry:
    group: int
    slot: int
    location: int
    units: int
    names_ptr: int
    names: tuple
    expanded: int
    toc: int

    @property
    def selector(self):
        return self.location >> 28

    @property
    def label(self):
        return '.'.join(self.names[:2]) or f'g{self.group}:{self.slot}'

    @property
    def stored_size(self):
        return self.units * 4 if self.group == 5 else self.units


class Res:
    """One Pres resource. Each language has its own 8-group directory table."""
    def __init__(self, stores, store, offset, span, label):
        self.stores, self.store, self.offset, self.span, self.label = stores, store, offset, span, label
        header = store.read(offset, 0x20)
        if header[:4] != b'Pres':
            raise ValueError(f'{label}: missing Pres signature at {offset:#x}')
        self.magic = header[:4]
        self.version = u32(header, 4)
        self.marker = u32(header, 8)
        self.total_languages = u32(header, 0x0c)
        self.table_count = u32(header, 0x1c)
        self.data_start = u32(header, 0x10)
        self.link = struct.unpack_from('<II', header, 0x14)
        self.master = None
        if self.link[0]:
            master_tag = self.link[0] >> 28
            master_store = stores.get(master_tag)
            master_size = self.link[1]
            master_at = (self.link[0] & 0x0fffffff) * 2048
            if (master_store is None or master_size <= 0 or
                    master_at + master_size > master_store.size):
                raise ValueError(f'{label}: invalid master link {self.link[0]:#x}/{master_size:#x}')
            self.master = (master_store, master_at, master_size)
        if not 1 <= self.table_count <= 6 or not 1 <= self.total_languages <= 6 or self.data_start > span:
            raise ValueError(f'{label}: invalid multi-language header')
        desc = []
        if self.table_count == 1:
            # Shared directory for all locales: the 8-group table starts at 0x20
            # with no descriptor array (small resources such as god_game_tree_rls).
            if 0x20 + 0x40 > min(self.data_start, span):
                raise ValueError(f'{label}: shared directory overlaps data')
            desc.append((0x20, self.data_start - 0x20))
        else:
            if 0x20 + self.table_count * 8 > min(self.data_start, span):
                raise ValueError(f'{label}: language descriptors overlap data')
            desc_raw = store.read(offset + 0x20, self.table_count * 8)
            for i in range(self.table_count):
                table_off, table_size = struct.unpack_from('<II', desc_raw, i * 8)
                desc.append((table_off, table_size))
        self.tables = desc
        self.lang_count = self.total_languages
        if self.data_start > 64 * 1024 * 1024:
            raise ValueError(f'{label}: directory exceeds bounded read limit')
        header_data = store.read(offset, self.data_start)
        self.entries = []
        for li, (table_off, table_size) in enumerate(desc):
            if (not table_off or table_size < 0x40 or
                    table_off + table_size > self.data_start or table_off + 0x40 > self.data_start):
                raise ValueError(f'{label}: invalid language table {li}')
            groups = [struct.unpack_from('<II', header_data, table_off + g * 8) for g in range(8)]
            lang = []
            for g, (directory, count) in enumerate(groups):
                entries = []
                for slot in range(count):
                    at = directory + slot * 32
                    if at + 32 > self.data_start:
                        raise ValueError(f'{label}: g{g}:{slot} outside directory')
                    loc, units, names_ptr, parts, expanded = struct.unpack_from('<4I12xI', header_data, at)
                    names = []
                    for k in range(parts):
                        if k >= 16 or names_ptr + k * 4 + 4 > self.data_start:
                            raise ValueError(f'{label}: bad name array g{g}:{slot}')
                        ptr = u32(header_data, names_ptr + k * 4)
                        end = header_data.find(b'\0', ptr, min(self.data_start, ptr + 1024))
                        if ptr < 0 or end < 0:
                            raise ValueError(f'{label}: bad name g{g}:{slot}')
                        names.append(header_data[ptr:end].decode('utf-8', 'replace'))
                    entries.append(Entry(g, slot, loc, units, names_ptr, tuple(names), expanded, at))
                lang.append(entries)
            self.entries.append(lang)
        if len(self.entries) == 1:
            # One shared table applies to every locale advertised by the header.
            self.entries *= self.lang_count

    def find(self, lang, group, name):
        hits = [e for e in self.entries[lang][group] if '.'.join(e.names[:2]) == name]
        if len(hits) != 1:
            raise ValueError(f'{self.label}[{lang}]: expected one {name} in group {group}, got {len(hits)}')
        return hits[0]

    def extent(self, entry):
        """Return (store, absolute_offset, stored_size) or None for loose/empty."""
        tag = entry.selector
        size = entry.stored_size
        if tag in (12, 13):
            rel = entry.location & 0x0fffffff
            if rel + size <= self.span:
                return self.store, self.offset + rel, size
            # Patched Pres envelopes store only updated directory tables and
            # link to the full base envelope via header fields 0x14/0x18.
            if self.master is not None:
                master_store, master_at, master_size = self.master
                if rel + size <= master_size:
                    return master_store, master_at + rel, size
            raise ValueError(f'{self.label}: inline {entry.label} exceeds resource and master')
        if tag == 3:
            return None
        if tag == 0 and entry.location == 0 and size == 0:
            return None
        target = self.stores.get(tag)
        if target is None:
            raise ValueError(f'{self.label}: unsupported selector {tag:x} for {entry.label}')
        at = (entry.location & 0x0fffffff) * 2048
        if at + size > target.size:
            raise ValueError(f'{self.label}: external {entry.label} exceeds {target.name}')
        return target, at, size

    def read(self, lang, group, name, max_bytes=16 * 1024 * 1024):
        entry = self.find(lang, group, name)
        return self.read_entry(entry, max_bytes)

    def read_entry(self, entry, max_bytes=16 * 1024 * 1024):
        ext = self.extent(entry)
        if ext is None:
            raise ValueError(f'{self.label}: {entry.label} has no payload')
        store, at, size = ext
        expected = entry.units * 4 if entry.group == 5 else entry.expanded
        if max(size, expected) > max_bytes:
            raise ValueError(f'{self.label}: {entry.label} exceeds bounded read limit')
        data = store.read(at, size)
        if is_blz4(data):
            data = blz4_decode(data, expected)
        elif len(data) != expected:
            # Group 5 word tables may have expanded == 0 and units*4 bytes.
            if not (entry.group == 5 and len(data) == size and not entry.expanded):
                raise ValueError(f'{self.label}: {entry.label} size {len(data)} != {expected}')
        return data

    def child(self, entry, label=None):
        ext = self.extent(entry)
        if ext is None:
            raise ValueError(f'{self.label}: {entry.label} has no payload')
        store, at, size = ext
        return Res(self.stores, store, at, size, label or f'{self.label}/{entry.label}')

    @property
    def language_count(self):
        return self.lang_count
