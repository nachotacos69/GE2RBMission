#!/usr/bin/env python3
"""Read-only byte, loader-relocation and guard-path checks for PCSE00789."""
import argparse
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
from build_ge2rb_patches import PATCHES, MISSIONORDER_SHA256, executable_offset, patch_module, sha
from vita_elf_inject import parse_elf, verify_self
from vita_relocations import read_relocations, relocated_segments, verify_patch_relocations


def signed(value, bits):
    return value - (1 << bits) if value & (1 << (bits - 1)) else value


def short_target(address, word, conditional):
    bits = 8 if conditional else 11
    return address + 4 + signed(word & ((1 << bits) - 1), bits) * 2


def guard_path(text, count):
    """Execute only the guard's CMP/MOVW/MOVT/short-branch instruction subset.

    Stops before stock positive-count code, the fatal assertion or publication.
    This is not a CPU/game emulator; unknown opcodes fail the regression.
    """
    pc, z, n, v = 0x1e4ca, False, False, False
    stops = (0x1e500, 0x1e4ee, 0x1e646)
    for _ in range(16):
        if pc in stops:
            return pc
        op, = struct.unpack_from('<H', text, pc)
        if op & 0xff00 == 0x2f00:  # CMP r7, #imm8
            left, right = count & 0xffffffff, op & 255
            result = (left - right) & 0xffffffff
            z, n = result == 0, bool(result & 0x80000000)
            v = bool((left ^ right) & (left ^ result) & 0x80000000)
            pc += 2
        elif op & 0xfbf0 in (0xf240, 0xf2c0):  # MOVW/MOVT preserve flags
            pc += 4
        elif op & 0xf000 == 0xd000:
            condition = op >> 8 & 15
            take = {0: z, 1: not z, 12: not z and n == v}[condition]
            pc = short_target(pc, op, True) if take else pc + 2
        elif op & 0xf800 == 0xe000:
            pc = short_target(pc, op, False)
        else:
            raise AssertionError(f'unexpected guard opcode {op:#x} at {pc:#x}')
    raise AssertionError('guard did not terminate')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('elf', nargs='?', type=Path, default=Path(
        '/storage/emulated/0/GE2RB/PCSE00789_FAGDEC/bin/missionorder.self.elf'))
    parser.add_argument('--self', dest='self_path', type=Path,
                        help='also verify a generated SELF has the exact expected segments')
    args = parser.parse_args()
    source = args.elf.read_bytes()
    assert sha(source) == MISSIONORDER_SHA256
    patched = bytearray(source)
    assert verify_patch_relocations(source, PATCHES) == dict(
        relocation_writes_checked=6441, patch_overlap=False)
    assert len(PATCHES) == 2
    for address, expected, replacement, _ in PATCHES:
        assert len(expected) == len(replacement) == 2
        at = executable_offset(source, address, len(expected))
        assert source[at:at + len(expected)] == expected
        patched[at:at + len(expected)] = replacement
    # The old hook passed byte/branch checks but overlapped a loader MOVW write.
    broken_patch = (0x8101e4cc, bytes.fromhex('18dc4df2e0400097'),
                    bytes.fromhex('00f0bb8016dc0ce0'), 'old broken hook')
    try:
        verify_patch_relocations(source, [broken_patch])
    except ValueError as error:
        assert '0x8101e4ce' in str(error)
    else:
        raise AssertionError('old relocation overlap was not rejected')
    broken = bytearray(source)
    old_at = executable_offset(source, broken_patch[0], 8)
    broken[old_at:old_at + 8] = broken_patch[2]
    _, segments = parse_elf(source)
    original_bases = {i: p[2] for i, p in enumerate(segments) if p[0] == 1}
    baseline = relocated_segments(source, original_bases)
    # Independent cross-check of every decoded relocation: at original load
    # addresses it must reproduce the FAGDec load-segment bytes, including BSS.
    for i, data in baseline.items():
        p = segments[i]
        assert data[:p[4]] == source[p[1]:p[1] + p[4]]
        assert not any(data[p[4]:])
    assert len(read_relocations(source)) == 6441
    for bases in (original_bases, {0: 0x82345000, 1: 0x83287000},
                  {0: 0x897ab000, 1: 0x8a125000}):
        stock = relocated_segments(source, bases)
        loaded = relocated_segments(patched, bases)
        old_loaded = relocated_segments(broken, bases)
        assert old_loaded[0][0x1e4cc:0x1e4d4] != broken_patch[2]
        for address, _, replacement, _ in PATCHES:
            offset = address - segments[0][2]
            assert loaded[0][offset:offset + 2] == replacement
            loaded[0][offset:offset + 2] = stock[0][offset:offset + 2]
        assert loaded == stock  # No differences outside the intended edits.
        text = relocated_segments(patched, bases)[0]
        for count, target in ((-2147483648, 0x1e4ee), (-1, 0x1e4ee),
                              (0, 0x1e646), (1, 0x1e500), (159, 0x1e500),
                              (160, 0x1e500), (2147483647, 0x1e500)):
            assert guard_path(text, count) == target
        assert text[0x1e500:0x1e646] == stock[0][0x1e500:0x1e646]
    # The compare, positive branch, MOVW and both null assertions are stock.
    for address, expected in ((0x8101e4ca, b'\x00\x2f'), (0x8101e4cc, b'\x18\xdc'),
                              (0x8101e4ce, bytes.fromhex('4df2e040')),
                              (0x8101e54c, b'\x08\xd1'), (0x8101e632, b'\x08\xd1')):
        at = executable_offset(source, address, len(expected))
        assert patched[at:at + len(expected)] == source[at:at + len(expected)] == expected
    if args.self_path:
        complete, _, _, _ = patch_module(source, ROOT / 'build/executable-test')
        verify_self(args.self_path.read_bytes(), complete)
    for address, expected, replacement, _ in PATCHES:
        at = executable_offset(source, address, len(expected))
        patched[at:at + len(expected)] = expected
    assert patched == source
    print('Executable guard: 6,441 relocation writes replayed at 3 load layouts; '
          'old corruption reproduced, zero/positive/negative paths and reverse check passed')
    if args.self_path:
        print(f'Generated SELF: exact load map and all segments verified: {args.self_path}')


if __name__ == '__main__':
    main()
