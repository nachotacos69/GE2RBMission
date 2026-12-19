#!/usr/bin/env python3
"""Reader for GOD EATER 2 RAGE BURST KST tables (312-byte mission rows)."""
import struct

KST_MAGIC = b'kst1\0\0\0\0'


def u16(data, at):
    return struct.unpack_from('<H', data, at)[0]


def u32(data, at):
    return struct.unpack_from('<I', data, at)[0]


class Kst:
    def __init__(self, data, stride=None):
        if len(data) < 32 or data[:8] != KST_MAGIC:
            raise ValueError('invalid KST signature')
        width, count, index, start = struct.unpack_from('<4I', data, 8)
        if stride is not None and width != stride:
            raise ValueError(f'expected KST stride {stride}, got {width}')
        if width < 2 or width > 4096:
            raise ValueError(f'invalid KST stride {width}')
        self.stride, self.count, self.index, self.rows_offset = width, count, index, start
        self.pool = start + count * width
        if not (24 <= index <= start - 8) or self.pool > len(data):
            raise ValueError('invalid KST row/index layout')
        pages, maximum = struct.unpack_from('<II', data, index)
        if maximum > 65535 or pages != 1 + maximum // 256 or index + 8 + pages * 36 > start:
            raise ValueError('invalid KST bitmap directory')
        self.data = data
        self.rows = {}
        for page in range(pages):
            first, *bits = struct.unpack_from('<9I', data, index + 8 + page * 36)
            if first != len(self.rows):
                raise ValueError(f'wrong KST row rank at page {page}')
            for word, mask in enumerate(bits):
                while mask:
                    bit = mask.bit_length() - 1
                    key = page * 256 + word * 32 + 31 - bit
                    mask ^= 1 << bit
                    pos = start + width * len(self.rows)
                    if len(self.rows) >= count or u16(data, pos) != key:
                        raise ValueError(f'KST row ID disagrees with bitmap for {key}')
                    self.rows[key] = data[pos:pos + width]
        if len(self.rows) != count or max(self.rows, default=-1) != maximum:
            raise ValueError('KST row count or maximum ID mismatch')

    def variable(self, row, pointer_offset, unit=1, capacity=4096):
        ptr = u32(row, pointer_offset)
        if not self.pool <= ptr <= len(self.data) - 2:
            raise ValueError(f'invalid KST variable pointer {ptr:#x} at row+{pointer_offset:#x}')
        count = u16(self.data, ptr)
        end = ptr + 2 + count * unit
        if count > capacity or end > len(self.data):
            raise ValueError(f'invalid KST variable length {count} at {ptr:#x}')
        return self.data[ptr + 2:end]

    def text(self, row, pointer_offset, capacity=4096):
        raw = self.variable(row, pointer_offset, 1, capacity)
        return raw.rstrip(b'\0').decode('utf-8')

    def mission(self, ident):
        row = self.rows[ident]
        return dict(id=u16(row, 0), time=u16(row, 2), type=row[4], variant=row[5],
                    difficulty=row[6], field=row[7],
                    title=self.text(row, 0x124, 256),
                    description=self.text(row, 0x128, 1024),
                    field_name=self.text(row, 0x12c, 256),
                    label2=self.text(row, 0x130, 256),
                    label3=self.text(row, 0x134, 256))
