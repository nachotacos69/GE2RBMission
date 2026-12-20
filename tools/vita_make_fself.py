#!/usr/bin/env python3
"""Wrap a Vita ELF in a fresh SDK FSELF, preserving every source segment byte."""
import argparse
import hashlib
import os
from pathlib import Path
import subprocess
import struct
import tempfile

from vita_elf_inject import inject, parse_elf, parse_sce, verify_self


def read_self_auth(path):
    """FAGDec SceSelfAuthInfo: authority, padding, capabilities, attributes, secret."""
    data = path.read_bytes()
    if len(data) != 0x90:
        raise ValueError('self_auth.bin must be exactly 0x90 bytes')
    authority, = struct.unpack_from('<Q', data)
    if authority >> 56 != 0x21:
        raise ValueError('expected a retail game program-authority ID (0x21...)')
    return data, authority


def make_fself(elf_path, sdk, *, compressed=True, self_auth=None):
    elf = elf_path.read_bytes()
    header, segments = parse_elf(elf)
    if header[1] not in (0xfe00, 0xfe04):
        raise ValueError('expected a Vita ET_SCE_EXEC or ET_SCE_RELEXEC ELF')
    for segment in segments:
        if segment[1] + segment[4] > len(elf):
            raise ValueError('ELF segment exceeds the input')
        if segment[7] > 0x1000:
            raise ValueError('SDK would change segment alignment; rebuild the ELF first')
    # SDK writes a module NID using p_paddr (EXEC) or e_entry (RELEXEC).
    # Check the location before passing an externally supplied ELF to that C tool.
    index = 0 if header[1] == 0xfe00 else header[4] >> 30
    if index >= len(segments) or segments[index][0] != 1:
        raise ValueError('invalid SDK module-info segment')
    module = segments[index]
    info = module[3] if header[1] == 0xfe00 else header[4] & 0x3fffffff
    if info + 56 > module[4]:
        raise ValueError('SDK module-NID write would exceed the segment')
    nid_offset = module[1] + info + 52
    command = [str(sdk / 'bin/vita-make-fself')]
    auth_report = {}
    if self_auth is not None:
        auth, authority = read_self_auth(self_auth)
        command.extend(['-a', hex(authority)])
        auth_report = dict(program_authority_id=f'0x{authority:016x}',
                           self_auth_sha256=hashlib.sha256(auth).hexdigest())
    if compressed:
        command.append('-c')
    if header[7] & 0x1000:
        command.append('-na')
    # Work from a private snapshot; the SDK never receives writable game inputs.
    scratch_root = Path(__file__).resolve().parents[1] / 'build/vita'
    scratch_root.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='vita-fself-', dir=scratch_root) as scratch:
        source = Path(scratch) / 'input.elf'
        target = Path(scratch) / 'output.self'
        source.write_bytes(elf)
        subprocess.run(command + [str(source), str(target)], check=True)
        # This new container already has the new ELF's layout. Replacing its
        # payload reverses the SDK's NID write, including its wrong EXEC offset
        # on FAGDec EBOOTs with p_paddr=0. No original SELF is needed.
        container, digest, _ = inject(target.read_bytes(), elf)
    verify_self(container, elf)
    sce = parse_sce(container)
    if self_auth is not None and struct.unpack_from('<Q', container, sce['appinfo_offset'])[0] != authority:
        raise ValueError('FSELF program authority differs from self_auth.bin')
    if sce['elf_filesize'] != len(elf) or sce['self_filesize'] != len(container):
        raise ValueError('FSELF length fields disagree with the output')
    return container, dict(format='VitaSDK FSELF', builder='vita-make-fself',
                           input_sha256=digest, output_sha256=hashlib.sha256(container).hexdigest(),
                           segment_bytes_verified=True, runtime_verified=False,
                            sdk_nid_write_restored_at=hex(nid_offset), retail_signature=False,
                            **auth_report)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--input', required=True, type=Path)
    parser.add_argument('--output', required=True, type=Path)
    parser.add_argument('--elf-sha256', required=True)
    parser.add_argument('--self-auth', type=Path, help='read-only FAGDec base-game self_auth.bin; required for retail authority')
    parser.add_argument('--sdk', type=Path, default=Path(os.environ.get('VITASDK', str(Path.home() / 'vitasdk'))))
    args = parser.parse_args()
    if args.input.resolve() == args.output.resolve():
        raise ValueError('output must differ from the input ELF')
    if hashlib.sha256(args.input.read_bytes()).hexdigest() != args.elf_sha256:
        raise ValueError('ELF source hash mismatch')
    container, report = make_fself(args.input, args.sdk, self_auth=args.self_auth)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(container)
    print(f"Verified FSELF: {args.output} SHA256={report['output_sha256']}")


if __name__ == '__main__':
    main()
