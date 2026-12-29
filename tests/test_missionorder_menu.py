#!/usr/bin/env python3
"""Execute the patched PCSE00789 menu instructions with stubbed external APIs.

Requires Unicorn 2.1.4 (optional test-only host dependency). For Termux:
  UNICORN_ARCHS=arm python3 -m pip install --no-binary=unicorn --no-deps \
      --target build/test-deps unicorn==2.1.4

This is instruction-level regression coverage, NOT a game/UI renderer emulator.
No protected game bytes are stored in this repository; reads the user's ELF.
"""
import argparse
from collections import deque
from pathlib import Path
import struct
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / 'tools'), str(ROOT / 'build/test-deps')]
try:
    from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_HOOK_CODE
    from unicorn.arm_const import (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3,
                                   UC_ARM_REG_R4, UC_ARM_REG_R5, UC_ARM_REG_R6, UC_ARM_REG_R7,
                                   UC_ARM_REG_R8, UC_ARM_REG_R9, UC_ARM_REG_R10, UC_ARM_REG_R11,
                                   UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_PC,
                                   UC_ARM_REG_C1_C0_2, UC_ARM_REG_FPEXC, UC_ARM_REG_S0)
except ImportError as error:
    raise SystemExit('Install test-only unicorn==2.1.4 (see this script header)') from error

from build_ge2rb_patches import patch_module
from missionorder_menu import PAYLOAD_VA, STOCK_TEXT_SIZE
from vita_elf_inject import parse_elf, verify_self
from vita_relocations import relocated_segments, read_relocations

REGS = (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3,
        UC_ARM_REG_R4, UC_ARM_REG_R5, UC_ARM_REG_R6, UC_ARM_REG_R7,
        UC_ARM_REG_R8, UC_ARM_REG_R9, UC_ARM_REG_R10, UC_ARM_REG_R11)
SOURCE = Path('/storage/emulated/0/GE2RB/PCSE00789_FAGDEC/bin/missionorder.self.elf')


class Machine:
    def __init__(self, elf, bases):
        self.cpu = Uc(UC_ARCH_ARM, UC_MODE_THUMB)
        self.base = bases[0]
        self.stubs, self.stops = {}, set()
        self.trace = deque(maxlen=14)
        for index, data in relocated_segments(elf, bases).items():
            self.cpu.mem_map(bases[index], (len(data) + 4095) & ~4095)
            self.cpu.mem_write(bases[index], bytes(data))
        self.cpu.mem_map(0x90000000, 0x800000)
        self.cpu.mem_map(0x91000000, 0x20000)
        self.cpu.mem_map(0x92000000, 0x1000)
        self.next = 0x90000000
        self.cpu.reg_write(UC_ARM_REG_C1_C0_2, 0xf << 20)
        self.cpu.reg_write(UC_ARM_REG_FPEXC, 0x40000000)
        self.cpu.hook_add(UC_HOOK_CODE, self._instruction)

    def va(self, address):
        return self.base + address - 0x81000000

    def reg(self, index, value=None):
        if value is not None:
            self.cpu.reg_write(REGS[index], value & 0xffffffff)
        return self.cpu.reg_read(REGS[index])

    def read(self, address, size):
        return bytes(self.cpu.mem_read(address, size))

    def text(self, address):
        return self.read(address, 256).split(b'\0', 1)[0].decode('utf-8')

    def write(self, address, data):
        self.cpu.mem_write(address, bytes(data))

    def word(self, address, value=None):
        if value is not None:
            self.write(address, struct.pack('<I', value & 0xffffffff))
        return struct.unpack('<I', self.read(address, 4))[0]

    def alloc(self, size):
        address = self.next
        self.next += (size + 15) & ~15
        assert self.next < 0x90800000
        return address

    def stub(self, address, callback):
        self.stubs[self.va(address)] = callback

    def _instruction(self, cpu, address, size, _):
        self.trace.append(hex(address))
        if address in self.stops:
            cpu.emu_stop()
        elif address in self.stubs:
            result = self.stubs[address]()
            if result is not None:
                self.reg(0, result)
            cpu.reg_write(UC_ARM_REG_PC, cpu.reg_read(UC_ARM_REG_LR))

    def run(self, address, *args, stops=(), setup=None):
        self.trace.clear()
        self.stops = {0x92000000, *(self.va(a) for a in stops)}
        for i in range(12):
            self.reg(i, 0x51510000 + i)
        for i, value in enumerate(args):
            self.reg(i, value)
        sp = 0x9101f000
        self.cpu.reg_write(UC_ARM_REG_SP, sp)
        self.cpu.reg_write(UC_ARM_REG_LR, 0x92000001)
        if setup:
            setup(sp)
        try:
            self.cpu.emu_start(self.va(address) | 1, 0, count=200000)
        except Exception as error:
            raise AssertionError(f'menu instruction error; trace={list(self.trace)}') from error
        pc = self.cpu.reg_read(UC_ARM_REG_PC)
        assert pc in self.stops, ('instruction budget exhausted', list(self.trace))
        return self.reg(0), pc


def parser_fixture(m, counts):
    parser = m.alloc(0x2a468)
    rows = {}
    for (kind, category), count in counts.items():
        bucket = parser + kind * 0x70bc + (category - 1) * 0x784
        m.word(bucket + 0x780, count)
        for index in range(count):
            row = m.alloc(0x138)
            ident = 20000 + kind * 1000 + category * 20 + index
            m.write(row, struct.pack('<H', ident))
            m.write(row + 4, bytes([kind]))
            m.word(bucket + index * 12, row)
            rows[kind, category, index] = (row, ident)
    return parser, rows


def test_lookup(m, symbols):
    counts = {(k, c): (k + c) % 3 for k in range(6) for c in range(1, 16)}
    counts[2, 7] = 2
    parser, rows = parser_fixture(m, counts)
    output = m.alloc(32)

    def copy_mission():
        # god_D01741C9 receives the actual KST pointer in r2 and stack arg 5
        # has survived BOTH branch hooks and the native lookup prologue.
        row = m.reg(2)
        assert m.reg(1) == output
        m.write(output, m.read(row, 8))

    m.stub(0x81022844, lambda: 1)  # god_30BD9003, native lookup BLX at 0x81000be8
    m.stub(0x81022b14, copy_mission)  # god_D01741C9, BLX at 0x81000bf0
    for kind in range(7):
        for category in range(1, 16):
            real = (2, 7) if kind == 6 else (kind, category)
            count = counts[real]
            value, _ = m.run(0x81000bfa, parser, kind, category)
            assert value == count, (kind, category, value, count)
            for index in range(count):
                row, ident = rows[(*real, index)]
                value, _ = m.run(0x81000d68, parser, kind, category, index)
                assert value == ident
                m.run(0x81000af4, parser, kind, category, index,
                      setup=lambda sp: m.word(sp, output))
                assert struct.unpack('<H', m.read(output, 2))[0] == ident
            for invalid in (count, 160, 0xffffffff):
                assert m.run(0x81000d68, parser, kind, category, invalid)[0] == 0
    for kind, category in ((7, 1), (255, 1), (0xffffffff, 1), (2, 0), (2, 16)):
        assert m.run(0x81000d68, parser, kind, category, 0)[0] == 0


def test_extras_enable_restore(m, symbols):
    def memcpy():
        assert m.reg(2) == 16
        m.write(m.reg(0), m.read(m.reg(1), m.reg(2)))

    m.stub(0x81023584, memcpy)
    for custom_count in (0, 1, 2, 13):
        counts = {(2, c): 1 for c in range(1, 6)}
        counts[2, 7] = custom_count
        parser, _ = parser_fixture(m, counts)
        assert m.run(0x81000ce4, parser)[0] == 5
        context = m.alloc(0x24e18)
        m.word(context + 0x24cb0, parser)
        source, target = m.alloc(16), m.alloc(16)
        original = bytes((1, 1, 1, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0))
        m.write(source, original)
        m.run(0x8101ed0a, target, source, 16, stops=(0x8101ed0e,),
              setup=lambda _: m.reg(10, context + 0x24000))
        expected = bytearray(original)
        expected[6] = bool(custom_count)
        assert m.read(target, 16) == expected
        # old extras/custom, old empty Defense Unit, new UI identity and stock
        cases = ((2, 6, 1), (2, 5, 1), (6, 0, 1), (0, 3, 1), (5, 0, 0), (255, 0, 0))
        for kind, category0, index in cases:
            def setup(_):
                m.reg(6, kind)
                m.reg(7, index)
                m.reg(8, category0)
                m.reg(9, parser)
            m.run(0x8101ed52, stops=(0x8101ed56,), setup=setup)
            got = m.reg(6), m.reg(8), m.reg(7)
            if kind == 6 or (kind == 2 and category0 == 6):
                expected_state = (6, 0, index) if custom_count else (0, 0, 0)
            elif kind == 2 and category0 == 5:
                expected_state = (2, 0, 0)
            elif kind == 255:
                expected_state = (0, 0, 0)
            else:
                expected_state = kind, category0, index
            assert got == expected_state, (kind, category0, custom_count, got)
        # Never hide a legitimate stock Defense Unit bucket.
        m.word(parser + 2 * 0x70bc + 5 * 0x784 + 0x780, 1)
        assert m.run(0x81000ce4, parser)[0] == 6
    parser, _ = parser_fixture(m, {(2, 7): 2})
    assert m.run(0x81000ce4, parser)[0] == 0  # custom-only never enables Extras


def test_routes_and_label(m, symbols):
    for kind in range(7):
        direct = kind in (3, 5, 6)
        result = m.run(0x810020a0, 0, kind, stops=(0x810020a8, 0x810020cc))[1]
        assert result == m.va(0x810020a8 if direct else 0x810020cc)
        result = m.run(0x810023c0, 0, kind, stops=(0x810023c8, 0x810023d0))[1]
        assert result == m.va(0x810023c8 if direct else 0x810023d0)
    output = m.alloc(256)
    called = []

    def stock_label():
        called.append(m.reg(1))
        m.write(m.reg(2), b'stock\0')

    m.stub(0x81023474, stock_label)
    for index in range(7):
        m.write(output, b'\xa5' * 256)
        m.run(0x810169d4, 0, 0x1234, output, 255, stops=(0x810169d8,),
              setup=lambda _: m.reg(5, index))
        expected = b'Custom Missions\0' if index == 6 else b'stock\0'
        assert m.read(output, len(expected)) == expected
        assert m.read(output + len(expected), 256 - len(expected)) == b'\xa5' * (256 - len(expected))
    assert called == [0x1234] * 6
    for count in (0, 1, 2):
        parser, _ = parser_fixture(m, {(2, 7): count})
        context, model = m.alloc(0x24e18), m.alloc(0x600)
        m.word(context, model)
        m.word(context + 0x24ca8, 6)
        m.word(context + 0x24cb0, parser)
        def setup(_):
            m.reg(2, context + 0x24c00)
            m.reg(4, context)
        m.run(0x8101e700, stops=(0x8101e954,), setup=setup)
        assert m.read(model + 0x29d, 16) == bytes([bool(count)]) + bytes(15)
    # Native array and confirmed-mission switches must both take their shared
    # lookup body for UI identity 6 rather than defaulting or indexing TBB[6].
    m.run(0x8101e4ae, stops=(0x8101e4be,), setup=lambda _: m.reg(6, 6))
    m.run(0x8101c516, 0, 6, stops=(0x8101c524,))


def test_type_constructor(m, symbols):
    """Run the entire stock constructor and selected-row update with stub UI.

    Checks that row 6 receives a complete label/enable state and can be selected
    without indexing a six-row array. Real renderer/layout remains device-only.
    """
    task, vtable = m.alloc(0x170), m.alloc(0x120)
    list_vtable, row_vtable = m.alloc(0x110), m.alloc(0xc0)
    state, coords = m.alloc(16), m.alloc(16)
    rows = m.alloc(7 * 0x60)
    m.word(task, vtable)
    m.word(task + 0x58, 1)
    m.word(task + 0x90, list_vtable)
    m.word(task + 0x104, state)
    m.word(state + 4, 6)
    m.word(task + 0x120, rows)
    enabled = bytes([1, 1, 1, 0, 1, 0, 1])
    m.write(task + 0x154, enabled)
    for index in range(7):
        m.word(rows + index * 0x60, row_vtable)
    fake = [0x8102ed00 + 4 * i for i in range(6)]
    m.word(vtable + 0x18, m.va(fake[0]) | 1)
    m.word(list_vtable + 0x100, m.va(fake[1]) | 1)
    m.word(row_vtable + 0x20, m.va(fake[2]) | 1)
    m.word(row_vtable + 0xb8, m.va(fake[3]) | 1)
    m.word(list_vtable + 0x18, m.va(fake[4]) | 1)
    m.stub(fake[0], lambda: 0)
    m.stub(fake[1], lambda: 7)
    m.stub(fake[3], lambda: coords)
    m.stub(fake[4], lambda: 1)
    labels, enables, counts = {}, {}, []

    def set_label():
        index = (m.reg(0) - rows) // 0x60
        assert 0 <= index < 7
        labels[index] = m.text(m.reg(1))

    def enable():
        if m.text(m.reg(1)) == 'Enable':
            index = (m.reg(0) - rows) // 0x60
            enables[index] = m.cpu.reg_read(UC_ARM_REG_S0)

    def stock_label():
        m.write(m.reg(2), m.text(m.reg(1)).encode() + b'\0')

    m.stub(fake[2], set_label)
    # Stub only UI/engine imports used by this constructor and selected-row
    # update. Assertions, bad vtable calls, and unknown imports are NOT ignored.
    for address in (0x810234a4, 0x810231d4, 0x81023264, 0x81023104,
                    0x81022e24, 0x81022e64, 0x81022ea4, 0x81022c44,
                    0x81022e14, 0x81022da4, 0x81022db4, 0x81022eb4,
                    0x81022e94, 0x81022cb4):
        m.stub(address, lambda: 1)
    m.stub(0x81022e34, lambda: counts.append(('allocate', m.reg(1))))
    m.stub(0x81022d04, lambda: counts.append((m.text(m.reg(1)), m.reg(2))))
    m.stub(0x81022d34, enable)
    m.stub(0x81023474, stock_label)
    # main_EC8ED74E (selected row's position -> cursor)
    m.stub(0x81023464, lambda: 1)
    m.run(0x81016902, task)
    assert counts == [('allocate', 7), ('Count', 7)]
    assert [labels[i] for i in range(6)] == [f'source_code_text_{1130 + i}' for i in range(6)]
    assert labels[6] == 'Custom Missions'
    assert enables == {i: 0x3f800000 if enabled[i] else 0 for i in range(7)}
    # Run the unchanged native input handler: byte 6 gates Cross acceptance.
    controller = m.alloc(16)
    m.word(controller + 4, 0x1000000)
    m.stub(0x81023484, lambda: controller)
    m.stub(0x810233f4, lambda: 6)
    m.stub(0x810233a4, lambda: 1)  # main_C5F1CFB8, accept/cancel sound
    m.stub(0x81022d84, lambda: 1)  # ui_3E3D2939, animation callback
    m.word(row_vtable + 0x34, m.va(fake[5]) | 1)
    selected = []
    m.stub(fake[5], lambda: selected.append(m.reg(0)))
    for active in (0, 1):
        m.write(task + 0x15a, bytes([active]))
        selected.clear()
        m.run(0x81016be4, task)
        assert selected == ([rows + 6 * 0x60] if active else [])


def test_array_publication(m, symbols):
    """Run the entire list builder, retaining failure/null/negative checks."""
    for count in (0, 1, 2, 13, 159, 160, -1):
        parser, rows = parser_fixture(m, {(2, 7): max(0, count)})
        m.word(parser + 2 * 0x70bc + 6 * 0x784 + 0x780, count)
        context, model = m.alloc(0x24e18), m.alloc(0x400)
        m.word(context, model)
        m.word(context + 0x24cb0, parser)
        m.word(context + 0x24ca8, 6)
        m.word(context + 0x24cac, 1)
        allocations, missions = [], []

        def allocate():
            size = m.reg(0)
            allocations.append(size)
            return m.alloc(size)

        def copy_mission():
            m.write(m.reg(1), m.read(m.reg(2), 2) + bytes([2, 4]))

        def make_card():
            missions.append((m.reg(3), struct.unpack('<H', m.read(m.reg(2), 2))[0]))

        m.stub(0x81023454, allocate)
        m.stub(0x81022844, lambda: 1)
        m.stub(0x81022b14, copy_mission)
        m.stub(0x8101a914, make_card)
        m.stub(0x81022924, lambda: 1)
        m.stub(0x81023084, lambda: 0)  # diagnostic logger
        _, pc = m.run(0x8101e41e, context, stops=(0x81023394,))
        if 0 <= count <= 159:
            assert pc == 0x92000000, (count, list(m.trace))
            assert m.word(model + 0x2b0) == count
            assert bool(m.word(model + 0x2b4)) == bool(count)
            assert m.word(context + 0x24df0) == m.word(model + 0x2b4)
            assert allocations == ([count * 0x488] if count else [])
            assert missions == [(i, rows[2, 7, i][1]) for i in range(count)]
        else:
            assert pc == m.va(0x81023394)
            assert not allocations
        if count == 1:
            m.word(context + 0x24df0, 0)
            m.stub(0x81023454, lambda: 0)  # positive allocation failure still fatal
            assert m.run(0x8101e41e, context, stops=(0x81023394,))[1] == m.va(0x81023394)


def check_layout(source, patched, records, report, bases):
    original_headers, a = parse_elf(source)
    changed_headers, b = parse_elf(patched)
    assert original_headers == changed_headers
    for i, (before, after) in enumerate(zip(a, b)):
        assert before[0] == after[0] and before[2:4] == after[2:4] and before[6:] == after[6:]
        if i:
            assert before[4:6] == after[4:6]
            assert source[before[1]:before[1] + before[4]] == patched[after[1]:after[1] + after[4]]
    # Record file offsets shift only; every relocation's semantic write is stock.
    def semantics(elf):
        return [(r.patch_segment, r.offset, r.symbol_segment, r.addend, r.code)
                for r in read_relocations(elf)]
    assert semantics(source) == semantics(patched)
    stock, loaded = relocated_segments(source, bases), relocated_segments(patched, bases)
    for record in records:
        offset = int(record['address'], 16) - 0x81000000
        after = bytes.fromhex(record['after'])
        assert loaded[0][offset:offset + len(after)] == after
        loaded[0][offset:offset + len(after)] = bytes.fromhex(record['before'])
    assert loaded[0][:STOCK_TEXT_SIZE] == stock[0]
    assert loaded[1] == stock[1]
    payload_at = PAYLOAD_VA - 0x81000000
    assert loaded[0][payload_at:payload_at + report['payload_size']] == patched[0xe0 + payload_at:0xe0 + payload_at + report['payload_size']]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--self', dest='self_path', type=Path)
    args = parser.parse_args()
    source = SOURCE.read_bytes()
    patched, records, relocations, report = patch_module(source, ROOT / 'build/menu-test')
    symbols = {name: int(address, 16) for name, address in report['symbols'].items()}
    for bases in ({0: 0x81000000, 1: 0x8102f000},
                  {0: 0x82345000, 1: 0x83287000},
                  {0: 0x897ab000, 1: 0x8a125000}):
        check_layout(source, patched, records, report, bases)
        # Fresh machines keep fixture allocation bounded and stubs independent.
        for test in (test_lookup, test_extras_enable_restore, test_routes_and_label,
                     test_type_constructor, test_array_publication):
            test(Machine(patched, bases), symbols)
    if args.self_path:
        verify_self(args.self_path.read_bytes(), patched)
    print('Mission Order: patched ARM/Thumb executed at 3 relocated layouts; '
          'stock/custom lookup, Extras isolation, labels, enable/no-clones, '
          'constructor/input, list publication/guards, forward/back, dispatch '
          'and saved-selection regression checks passed')


if __name__ == '__main__':
    main()
