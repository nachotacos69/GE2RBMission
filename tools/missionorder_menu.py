#!/usr/bin/env python3
"""Assemble and inject a bounded, position-independent Mission Order UI shim.

The original executable segment has no code cave. Grow it into its own unused
VA tail, shift ONLY later file offsets, and retain both load VAs and all stock
relocation records. No independent segment or hard-coded runtime base is added.
"""
from pathlib import Path
import shutil
import struct
import subprocess

from vita_elf_inject import parse_elf

TOOLS = Path(__file__).resolve().parent
PAYLOAD_VA = 0x8102e860
STOCK_TEXT_SIZE = 0x2e85c
FILE_GROWTH = 0x7a0


def branch(address, target, link=False):
    """Thumb-2 B.W/BL T4, with its signed 25-bit PC-relative displacement."""
    delta = target - address - 4
    if delta & 1 or not -(1 << 24) <= delta < 1 << 24:
        raise ValueError('Thumb branch target out of range/alignment')
    imm = delta & 0x1ffffff
    s, i1, i2 = imm >> 24, imm >> 23 & 1, imm >> 22 & 1
    j1, j2 = 1 ^ i1 ^ s, 1 ^ i2 ^ s
    return struct.pack('<HH', 0xf000 | s << 10 | (imm >> 12 & 1023),
                       (0xd000 if link else 0x9000) | j1 << 13 | j2 << 11 | (imm >> 1 & 2047))


def assemble(work):
    work = Path(work)
    work.mkdir(parents=True, exist_ok=True)
    for tool in ('clang', 'ld.lld', 'llvm-objcopy', 'llvm-nm'):
        if not shutil.which(tool):
            raise ValueError(f'{tool} is required to assemble the ARMv7 menu shim')
    obj, elf, raw = (work / f'missionorder-menu.{ext}' for ext in ('o', 'elf', 'bin'))
    subprocess.run(['clang', '--target=armv7a-none-eabi', '-c', str(TOOLS / 'missionorder_menu.S'),
                    '-o', str(obj)], check=True)
    subprocess.run(['ld.lld', '-T', str(TOOLS / 'missionorder_menu.ld'), str(obj),
                    '-o', str(elf)], check=True)
    subprocess.run(['llvm-objcopy', '-O', 'binary', '--only-section=.text', str(elf), str(raw)], check=True)
    symbols = {}
    for line in subprocess.check_output(['llvm-nm', '--defined-only', str(elf)], text=True).splitlines():
        address, kind, name = line.split()
        if name.startswith('menu_'):
            symbols[name] = int(address, 16)
    data = raw.read_bytes()
    if not data or PAYLOAD_VA + len(data) > 0x8102effc:
        raise ValueError('menu shim exceeds the original text/data VA gap')
    return data, symbols


def menu_patches(symbols):
    def hook(address, before, symbol, *, call=False):
        expected = bytes.fromhex(before)
        replacement = branch(address, symbols[symbol], call)
        if len(expected) < 4 or len(expected) % 2:
            raise ValueError('hook footprint must contain whole Thumb instructions')
        return (address, expected, replacement + b'\x00\xbf' * ((len(expected) - 4) // 2), symbol)

    return (
        hook(0x81000bfa, '70b582b0', 'menu_count'),
        hook(0x81000af4, '2de9f041', 'menu_lookup'),
        hook(0x81000d68, '10b547f2bc04', 'menu_saved_id'),
        hook(0x81000ce4, '4ef6f801', 'menu_extras_highest'),
        hook(0x8101ed0a, '04f03cec', 'menu_enable_copy', call=True),
        (0x8101699e, bytes.fromhex('0621'), bytes.fromhex('0721'), 'type UI: allocate seven rows'),
        (0x810169b0, bytes.fromhex('0622'), bytes.fromhex('0722'), 'type UI: Count = 7'),
        (0x81016a4e, bytes.fromhex('062d'), bytes.fromhex('072d'), 'type UI: populate seven rows'),
        hook(0x810169d4, '0cf04eed', 'menu_label', call=True),
        hook(0x810020a0, '032901d0052911d1', 'menu_forward'),
        hook(0x810023c0, '032901d0052903d1', 'menu_back'),
        hook(0x8101e700, 'd2f8a810', 'menu_difficulty'),
        (0x8101e4ae, bytes.fromhex('052e'), bytes.fromhex('062e'), 'array dispatch: UI type <= 6'),
        (0x8101e4b4, bytes.fromhex('dfe806f0'), bytes.fromhex('03e000bf'), 'array dispatch: shared stock body'),
        (0x8101c516, bytes.fromhex('0529'), bytes.fromhex('0629'), 'chosen mission dispatch: UI type <= 6'),
        (0x8101c51a, bytes.fromhex('dfe801f0'), bytes.fromhex('03e000bf'), 'chosen mission dispatch: shared stock lookup'),
        hook(0x8101ed52, '08f10102', 'menu_restore'),
    )


def extend_text(elf, payload):
    header, segments = parse_elf(elf)
    text, data = segments[:2]
    if header[6] or (text[1], text[2], text[4], text[5]) != (0xe0, 0x81000000, STOCK_TEXT_SIZE, STOCK_TEXT_SIZE):
        raise ValueError('unexpected stock text/section layout')
    new_size = STOCK_TEXT_SIZE + FILE_GROWTH
    if PAYLOAD_VA + len(payload) > text[2] + new_size or text[2] + new_size > data[2]:
        raise ValueError('menu shim overlaps the data segment')
    insertion = text[1] + text[4]
    extra = bytearray(FILE_GROWTH)
    at = PAYLOAD_VA - text[2] - text[4]
    extra[at:at + len(payload)] = payload
    out = bytearray(elf[:insertion]) + extra + elf[insertion:]
    for i, segment in enumerate(segments):
        values = list(segment)
        if i == 0:
            values[4] = values[5] = new_size
        elif values[1] >= insertion:
            values[1] += FILE_GROWTH
        else:
            raise ValueError('unexpected overlapping file segment')
        struct.pack_into('<8I', out, header[5] + i * header[9], *values)
    return out


def reverse_text(elf):
    """Undo the exact file-layout extension for the builder's reverse check."""
    header, segments = parse_elf(elf)
    insertion = 0xe0 + STOCK_TEXT_SIZE
    if segments[0][4:6] != (STOCK_TEXT_SIZE + FILE_GROWTH,) * 2:
        raise ValueError('unexpected extended text layout')
    out = bytearray(elf[:insertion]) + elf[insertion + FILE_GROWTH:]
    for i, segment in enumerate(segments):
        values = list(segment)
        if i == 0:
            values[4] = values[5] = STOCK_TEXT_SIZE
        else:
            values[1] -= FILE_GROWTH
        struct.pack_into('<8I', out, header[5] + i * header[9], *values)
    return out
