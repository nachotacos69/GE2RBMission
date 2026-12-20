#!/usr/bin/env python3
"""Safely inject a patched ELF into an unencrypted Vita SELF container.

This follows TeamFAPS/PSVita-RE-tools' vita-elf-inject format model, while
preserving the ELF header at SCE_header.elf_offset. The upstream injector's
write-back path targets header_len, which overlaps the first segment in the
VitaSDK SELF layout used here.
"""
import argparse
import hashlib
from pathlib import Path
import struct
import zlib


SCE_HEADER = '<4sIHHI14Q'
ELF_HEADER = '<16sHHIIIIIHHHHHH'
PHDR = '<8I'
SEGMENT_INFO = '<QQQQ'


def digest(data):
    return hashlib.sha256(data).hexdigest()


def u32(data, offset):
    return struct.unpack_from('<I', data, offset)[0]


def align(value, boundary):
    return (value + boundary - 1) & ~(boundary - 1)


def fail(message):
    raise ValueError(message)


def parse_sce(data):
    if len(data) < struct.calcsize(SCE_HEADER):
        fail('SELF is shorter than its header')
    h = struct.unpack_from(SCE_HEADER, data)
    names = ('magic', 'version', 'sdk_type', 'header_type', 'metadata_offset',
             'header_len', 'elf_filesize', 'self_filesize', 'unknown',
             'self_offset', 'appinfo_offset', 'elf_offset', 'phdr_offset',
             'shdr_offset', 'section_info_offset', 'sceversion_offset',
             'controlinfo_offset', 'controlinfo_size', 'padding')
    result = dict(zip(names, h))
    if result['magic'] != b'SCE\0':
        fail('input is not a Vita SELF (missing SCE\\0 magic)')
    if result['header_len'] > len(data) or result['header_len'] < 0x100:
        fail('SELF header length is outside the input')
    if result['self_filesize'] and result['self_filesize'] > len(data):
        fail('SELF file-size field exceeds the input')
    if result['elf_offset'] + struct.calcsize(ELF_HEADER) > result['header_len']:
        fail('inner ELF header is outside the SELF header')
    if result['phdr_offset'] >= result['header_len']:
        fail('program headers are outside the SELF header')
    return result


def parse_elf(data, offset=0):
    if offset + struct.calcsize(ELF_HEADER) > len(data):
        fail('ELF header is outside the input')
    h = struct.unpack_from(ELF_HEADER, data, offset)
    if h[0][:7] != b'\x7fELF\x01\x01\x01' or h[2] != 40:
        fail('expected little-endian ELF32 ARM')
    if h[9] != struct.calcsize(PHDR) or h[10] == 0:
        fail('unsupported ELF program-header table')
    ph_end = offset + h[5] + h[9] * h[10]
    if h[5] < struct.calcsize(ELF_HEADER) or ph_end > len(data):
        fail('ELF program-header table is outside the input')
    phdrs = [struct.unpack_from(PHDR, data, offset + h[5] + i * h[9])
             for i in range(h[10])]
    return h, phdrs


def parse_inner_elf(data, sce):
    if sce['elf_offset'] + struct.calcsize(ELF_HEADER) > sce['header_len']:
        fail('inner ELF header is outside the SELF header')
    header = struct.unpack_from(ELF_HEADER, data, sce['elf_offset'])
    if header[0][:7] != b'\x7fELF\x01\x01\x01' or header[2] != 40:
        fail('SELF inner image is not ELF32 ARM')
    size = header[9] * header[10]
    if sce['phdr_offset'] + size > sce['header_len']:
        fail('SELF program-header table is outside its header')
    phdrs = [struct.unpack_from(PHDR, data, sce['phdr_offset'] + i * header[9])
             for i in range(header[10])]
    return header, phdrs


def verify_self(container, source):
    """Require the same load map and exact segment bytes as the source ELF."""
    sce = parse_sce(container)
    _, headers = parse_inner_elf(container, sce)
    _, expected = parse_elf(source)
    if headers != expected:
        fail('SELF load map differs from the known ELF')
    for i, header in enumerate(headers):
        info_at = sce['section_info_offset'] + i * struct.calcsize(SEGMENT_INFO)
        if info_at + struct.calcsize(SEGMENT_INFO) > sce['header_len']:
            fail('SELF segment-info table is outside the header')
        at, size, compression, encryption = struct.unpack_from(SEGMENT_INFO, container, info_at)
        if encryption != 2 or at < sce['header_len'] or at + size > len(container):
            fail('SELF segment is encrypted or outside its bounds')
        packed = container[at:at + size]
        if compression == 2:
            decoder = zlib.decompressobj()
            raw = decoder.decompress(packed, header[4] + 1)
            if not decoder.eof or decoder.unused_data or decoder.unconsumed_tail:
                fail('invalid SELF compressed segment')
        elif compression == 1:
            raw = packed
        else:
            fail('unsupported SELF compression')
        if raw != source[header[1]:header[1] + header[4]]:
            fail('SELF segment differs from the expected ELF')


def control_digest(out, sce, elf_digest):
    start = sce['controlinfo_offset']
    end = start + sce['controlinfo_size']
    if start < 0 or end > sce['header_len']:
        fail('control-info range is outside SELF header')
    pos = start
    found = False
    has_npdrm = False
    while pos + 16 <= end:
        kind, size, next_ptr = struct.unpack_from('<IIQ', out, pos)
        if size < 16 or pos + size > end:
            fail('invalid control-info record')
        if kind == 4:
            if size < 0x50:
                fail('type-4 control-info record is too short for an ELF digest')
            # 0x10-byte common header + 0x14-byte constant precede SHA-256.
            # +0x44 padding and +0x48 firmware must remain intact.
            out[pos + 0x24:pos + 0x44] = bytes.fromhex(elf_digest)
            found = True
        if kind == 5:
            has_npdrm = True
        # Type 5 is deliberately preserved. A new NPDRM signature cannot be
        # generated by this tool, so the caller must validate the target on its
        # own isolated Vita before attempting deployment.
        if not next_ptr:
            break
        pos += size
    if not found:
        fail('SELF has no type-4 ELF digest control record')
    return has_npdrm


def inject(self_data, elf_data):
    sce = parse_sce(self_data)
    # Compare the actual inner ELF independently so a container with a
    # different load map fails.
    inner_header, inner_phdrs = parse_inner_elf(self_data, sce)
    replacement_header, replacement_phdrs = parse_elf(elf_data)
    if inner_header[9:11] != replacement_header[9:11]:
        fail('replacement ELF program-header size/count differs from SELF')
    for i, (old, new) in enumerate(zip(inner_phdrs, replacement_phdrs)):
        if old != new:
            fail(f'ELF program header {i} differs from SELF')

    count = replacement_header[10]
    si_start = sce['section_info_offset']
    si_end = si_start + count * struct.calcsize(SEGMENT_INFO)
    if si_start < 0 or si_end > sce['header_len']:
        fail('SELF section-info table is outside its header')
    infos = [list(struct.unpack_from(SEGMENT_INFO, self_data,
                                     si_start + i * struct.calcsize(SEGMENT_INFO)))
             for i in range(count)]

    out = bytearray(self_data[:sce['header_len']])
    first_segment = min(info[0] for info in infos)
    next_offset = max(sce['header_len'], first_segment)
    payloads = []
    for i, phdr in enumerate(replacement_phdrs):
        p_type, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_flags, p_align = phdr
        if p_offset + p_filesz > len(elf_data):
            fail(f'replacement ELF segment {i} exceeds file bounds')
        _old_offset, _old_length, compression, encryption = infos[i]
        if encryption != 2:
            fail(f'SELF segment {i} is encrypted; refusing to rewrite it')
        raw = elf_data[p_offset:p_offset + p_filesz]
        if compression == 1:
            packed = raw
        elif compression == 2:
            packed = zlib.compress(raw)
        else:
            fail(f'SELF segment {i} has unsupported compression mode {compression}')
        next_offset = align(next_offset, 0x10)
        infos[i][0] = next_offset
        infos[i][1] = len(packed)
        payloads.append((next_offset, packed))
        next_offset += len(packed)

    if len(out) < sce['header_len']:
        out.extend(b'\0' * (sce['header_len'] - len(out)))
    for offset, packed in payloads:
        if len(out) < offset:
            out.extend(b'\0' * (offset - len(out)))
        out.extend(packed)

    # Replace only the inner ELF header and program headers in their SCE header
    # locations. Do not write them at header_len: that is segment data here.
    out[sce['elf_offset']:sce['elf_offset'] + struct.calcsize(ELF_HEADER)] = elf_data[:struct.calcsize(ELF_HEADER)]
    phdr_bytes = elf_data[replacement_header[5]:replacement_header[5] + count * replacement_header[9]]
    out[sce['phdr_offset']:sce['phdr_offset'] + len(phdr_bytes)] = phdr_bytes
    for i, info in enumerate(infos):
        struct.pack_into(SEGMENT_INFO, out, si_start + i * struct.calcsize(SEGMENT_INFO), *info)

    elf_digest = digest(elf_data)
    has_npdrm = control_digest(out, sce, elf_digest)
    struct.pack_into('<Q', out, 24, len(elf_data))
    struct.pack_into('<Q', out, 32, len(out))
    return bytes(out), elf_digest, has_npdrm


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('self_file', type=Path, help='copied, unencrypted SELF container')
    parser.add_argument('elf_file', type=Path, help='matching patched ELF')
    parser.add_argument('--output', required=True, type=Path)
    parser.add_argument('--self-sha256', required=True)
    parser.add_argument('--elf-sha256', required=True)
    args = parser.parse_args()

    self_data = args.self_file.read_bytes()
    elf_data = args.elf_file.read_bytes()
    if digest(self_data).lower() != args.self_sha256.lower():
        fail('SELF SHA-256 does not match the requested source')
    if digest(elf_data).lower() != args.elf_sha256.lower():
        fail('ELF SHA-256 does not match the requested source')
    output, elf_digest, has_npdrm = inject(self_data, elf_data)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(output)
    print(f'input SELF sha256  {digest(self_data)}')
    print(f'input ELF sha256   {digest(elf_data)}')
    print(f'embedded ELF digest {elf_digest}')
    if has_npdrm:
        print('warning: SELF contains type-5 NPDRM control info; authentication is not re-signed')
    print(f'output SELF sha256 {digest(output)}')
    print(f'output SELF        {args.output}')


if __name__ == '__main__':
    main()
