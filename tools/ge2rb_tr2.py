#!/usr/bin/env python3
"""Reader for GOD EATER 2 RAGE BURST shared-ID .tr2 tables."""
import struct

TR2_MAGIC = b'.tr2\x02\x00\xdf\x07'
TYPE_WIDTH = {'INT8': 1, 'UINT8': 1, 'INT16': 2, 'UINT16': 2,
              'INT32': 4, 'UINT32': 4, 'FLOAT32': 4}


def u32(data, at):
    return struct.unpack_from('<I', data, at)[0]


class Tr2:
    def __init__(self, data, name=None):
        if len(data) < 64 or data[:8] != TR2_MAGIC:
            raise ValueError('invalid TR2 signature')
        self.header_name = data[8:56].split(b'\0', 1)[0].decode('ascii', 'replace')
        if name is not None and self.header_name != name:
            raise ValueError(f'expected TR2 {name!r}, got {self.header_name!r}')
        start, fields = struct.unpack_from('<II', data, 56)
        if start != 64 or not fields or start + fields * 20 > len(data):
            raise ValueError('invalid TR2 column directory')
        at = start + fields * 20
        if at + 4 > len(data):
            raise ValueError('truncated TR2 ID table')
        count = u32(data, at)
        ids_end = at + 4 + count * 4
        if ids_end > len(data):
            raise ValueError('truncated TR2 ID table')
        self.ids = struct.unpack_from(f'<{count}I', data, at + 4)
        if any(a >= b for a, b in zip(self.ids, self.ids[1:])):
            raise ValueError('TR2 IDs are not sorted and unique')
        self.columns = {}
        self.column_list = []
        for i in range(fields):
            index, pos, flags, size, expanded = struct.unpack_from('<5I', data, start + i * 20)
            if index != i or not pos or pos + size > len(data):
                raise ValueError(f'invalid TR2 column {i} header')
            key = data[pos:pos + 48].split(b'\0', 1)[0].decode('ascii')
            if not key or key in self.columns:
                raise ValueError(f'invalid TR2 column name {i}: {key!r}')
            minimum = 128 + 4 * (count + 2)
            if size < minimum or expanded != size or u32(data, pos + 124) != count:
                raise ValueError(f'invalid TR2 column {key} directory')
            offsets = struct.unpack_from(f'<{count + 1}I', data, pos + 128)
            if offsets[0] < minimum or offsets[-1] > size or any(a > b for a, b in zip(offsets, offsets[1:])):
                raise ValueError(f'invalid TR2 cell offsets in {key}')
            pos_type = data[pos + 64:pos + 112].split(b'\0', 1)[0].decode('ascii', 'replace')
            self.columns[key] = (pos, offsets, flags, size, expanded, pos_type)
            self.column_list.append(key)
        self.data = data

    def __len__(self):
        return len(self.ids)

    def row_index(self, ident):
        try:
            return self.ids.index(ident)
        except ValueError:
            raise KeyError(ident) from None

    def cell(self, column, row):
        if column not in self.columns:
            raise KeyError(column)
        pos, offsets, *_ = self.columns[column]
        return self.data[pos + offsets[row]:pos + offsets[row + 1]]

    def cell_by_id(self, column, ident):
        return self.cell(column, self.row_index(ident))

    def numbers(self, column, fmt):
        size = struct.calcsize('<' + fmt)
        out = []
        for i in range(len(self.ids)):
            cell = self.cell(column, i)
            if len(cell) != size:
                raise ValueError(f'{column}: expected {size}-byte numeric cell, got {len(cell)}')
            out.append(struct.unpack('<' + fmt, cell)[0])
        return out

    def type_name(self, column):
        return self.columns[column][5] if column in self.columns else None
