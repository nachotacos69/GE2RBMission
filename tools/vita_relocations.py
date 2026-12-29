#!/usr/bin/env python3
"""Bounded SCE relocation checks for the hash-guarded missionorder ELF.

Only formats 0/1 and ABS32/THM_MOVW/THM_MOVT occur in this input. Reject other
formats/codes rather than pretending this is a complete Vita loader. The
compact format-1 offset uses 10 bits of word 2, not the old SDK header's 20.
Reference: Vita3K kernel/src/relocation.cpp, EntryFormat0/1 and relocate_entry.
"""
from dataclasses import dataclass
import struct

from vita_elf_inject import parse_elf


@dataclass(frozen=True)
class Relocation:
    record_offset: int
    patch_segment: int
    offset: int
    symbol_segment: int
    addend: int
    code: int


def read_relocations(elf):
    _, segments = parse_elf(elf)
    writes = []
    for segment in segments:
        if segment[0] != 0x60000000:  # PT_SCE_RELA
            continue
        at, end = segment[1], segment[1] + segment[4]
        if end > len(elf):
            raise ValueError('SCE relocation segment exceeds ELF')
        while at < end:
            if at + 8 > end:
                raise ValueError('truncated SCE relocation record')
            word, extra = struct.unpack_from('<II', elf, at)
            form, symbol, code, dest = word & 15, word >> 4 & 15, word >> 8 & 255, word >> 16 & 15
            if form == 0:
                if at + 12 > end:
                    raise ValueError('truncated long SCE relocation')
                offset, = struct.unpack_from('<I', elf, at + 8)
                addend, size = extra, 12
                targets = [(offset, code)]
                second = word >> 20 & 255
                if second:
                    targets.append((offset + (word >> 28) * 2, second))
            elif form == 1:
                offset = word >> 20 | (extra & 1023) << 12
                addend, size = extra >> 10, 8
                targets = [(offset, code)]
            else:
                raise ValueError(f'unsupported SCE relocation format {form} at {at:#x}')
            if dest >= len(segments) or segments[dest][0] != 1:
                raise ValueError('SCE relocation has invalid destination segment')
            if symbol != 15 and (symbol >= len(segments) or segments[symbol][0] != 1):
                raise ValueError('SCE relocation has invalid symbol segment')
            for offset, code in targets:
                if code == 0:
                    continue
                if code not in (2, 47, 48):
                    raise ValueError(f'unsupported ARM relocation type {code} at {at:#x}')
                if offset + 4 > segments[dest][5]:
                    raise ValueError(f'SCE relocation target exceeds segment at {at:#x}')
                writes.append(Relocation(at, dest, offset, symbol, addend, code))
            at += size
    if not writes:
        raise ValueError('expected nonempty SCE relocation tables')
    return writes


def verify_patch_relocations(elf, patches):
    """Reject even a partial overlap with any loader-written instruction/word."""
    _, segments = parse_elf(elf)
    writes = read_relocations(elf)
    for relocation in writes:
        target = segments[relocation.patch_segment][2] + relocation.offset
        for address, before, after, _ in patches:
            if len(before) != len(after):
                raise ValueError('patch must preserve its instruction footprint')
            if address < target + 4 and target < address + len(after):
                raise ValueError(f'patch at {address:#x} overlaps relocation type '
                                 f'{relocation.code} at {target:#x} '
                                 f'(record {relocation.record_offset:#x})')
    return dict(relocation_writes_checked=len(writes), patch_overlap=False)


def relocated_segments(elf, bases):
    """Replay the supported loader writes, for host regression tests only."""
    _, segments = parse_elf(elf)
    loaded = {}
    for i, segment in enumerate(segments):
        if segment[0] != 1:
            continue
        if segment[4] > segment[5] or segment[1] + segment[4] > len(elf):
            raise ValueError('invalid load segment size')
        loaded[i] = bytearray(segment[5])
        loaded[i][:segment[4]] = elf[segment[1]:segment[1] + segment[4]]
    for relocation in read_relocations(elf):
        value = (0 if relocation.symbol_segment == 15 else bases[relocation.symbol_segment])
        value = (value + relocation.addend) & 0xffffffff
        data, offset = loaded[relocation.patch_segment], relocation.offset
        if relocation.code == 2:
            struct.pack_into('<I', data, offset, value)
        else:
            immediate = value & 65535 if relocation.code == 47 else value >> 16
            upper, lower = struct.unpack_from('<HH', data, offset)
            upper = (upper & ~0x040f) | (immediate >> 12) | (immediate >> 11 & 1) << 10
            lower = (lower & ~0x70ff) | (immediate >> 8 & 7) << 12 | (immediate & 255)
            struct.pack_into('<HH', data, offset, upper, lower)
    return loaded
