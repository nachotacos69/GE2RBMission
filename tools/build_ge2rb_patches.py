#!/usr/bin/env python3
"""Build guarded PCSE00789 executable patches (missionorder FSELF) on the host.

PCSE00789 stores Survival continuation chains in the mission.kst row itself
(row +0x102 seven-entry ID list, +0x110 count, +0x112 byte flag, read by
getSurvivalDBMissionCntx / survivalDBSetupMission in EBOOT), so no EBOOT
survival dispatcher patch is needed. Mission Order gains a seventh virtual UI
entry, backed by its existing type-2/category-7 custom bucket. Native parser
types/allocations and all stock labels remain unchanged. The reserved custom
bucket is excluded from Extras. Zero-count-only handling is retained.

The patched missionorder ELF is wrapped as a fresh FSELF with the supplied
FAGDec base-game self_auth.bin authority so it can be deployed through
ux0:rePatch/PCSE00789/ without a boot mismatch.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import struct
import sys

TOOLS = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS))
from vita_make_fself import make_fself, read_self_auth  # noqa: E402
from vita_relocations import verify_patch_relocations  # noqa: E402
from missionorder_menu import assemble, menu_patches, extend_text, reverse_text, PAYLOAD_VA  # noqa: E402

MISSIONORDER_SHA256 = '82c8a95c5f36a5f5eb4d0b47424f3cae85c99677943a72fc749de7fa64156de1'
SELF_AUTH_SHA256 = 'a0e9428a03db4362f998a069650aea087eb001c2e04195b4589228fd13f0b7f8'
# Replace the old three unconditional assertion bypasses from the STOCK ELF.
# Keep the stock BGT at 0x8101e4cc: positive counts use entirely stock code.
# MOVW/MOVT do not change flags. Nonpositive counts reach 0x8101e4d2 with the
# original CMP flags: negative -> fatal assertion; zero -> publication.
# Do not replace the MOVW at 0x8101e4ce: the loader relocates it and would
# overwrite a wider branch placed across it (the previous eight-byte hook).
PATCHES = (
    (0x8101e4d2, bytes.fromhex('0097'), bytes.fromhex('0cd1'),
     'bne 0x8101e4ee: nonpositive path rejects negative counts; zero falls through'),
    (0x8101e4dc, bytes.fromhex('291c'), bytes.fromhex('b3e0'),
     'b 0x8101e646: publish zero count/null array, without allocating'),
)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def executable_offset(data, address, size):
    ident, etype, machine, version, entry, phoff, shoff, flags, ehsize, phentsize, phnum, *rest = \
        struct.unpack_from('<16sHHIIIIIHHHHHH', data)
    if ident[:7] != b'\x7fELF\x01\x01\x01' or machine != 40 or etype not in (0xfe00, 0xfe04):
        raise ValueError('expected little-endian Vita ARM ELF')
    if phoff + phnum * phentsize > len(data):
        raise ValueError('invalid ELF program headers')
    hits = []
    for i in range(phnum):
        p_type, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_flags, p_align = \
            struct.unpack_from('<8I', data, phoff + i * phentsize)
        if p_type == 1 and p_flags & 1 and p_vaddr <= address and address + size <= p_vaddr + p_filesz:
            hits.append(p_offset + address - p_vaddr)
    if len(hits) != 1:
        raise ValueError(f'{address:#x} maps to {len(hits)} executable segments')
    return hits[0]


def build(input_root, output, sdk, self_auth=None):
    root = Path(input_root)
    src_path = root / 'bin' / 'missionorder.self.elf'
    auth_path = Path(self_auth) if self_auth else root / 'self_auth.bin'
    source = src_path.read_bytes()
    if sha(source) != MISSIONORDER_SHA256:
        raise ValueError(f'missionorder source SHA-256 mismatch: {sha(source)}')
    auth, authority = read_self_auth(auth_path)
    if sha(auth) != SELF_AUTH_SHA256:
        raise ValueError('unexpected self_auth.bin')
    if struct.unpack_from('<H', source, 16)[0] not in (0xfe00, 0xfe04):
        raise ValueError('expected ET_SCE_EXEC or ET_SCE_RELEXEC missionorder ELF')
    work = TOOLS.parent / 'build' / 'vita' / 'ge2rb-patches'
    patched, records, relocation_report, menu_report = patch_module(source, work)

    output = Path(output)
    output.mkdir(parents=True, exist_ok=True)
    patched_elf = work / 'missionorder.patched.elf'
    patched_elf.write_bytes(bytes(patched))
    container, report = make_fself(patched_elf, Path(sdk), self_auth=auth_path)
    target = output / 'fself' / 'bin' / 'missionorder.self'
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_bytes(container)
    (output / 'fself' / 'self_auth.bin').write_bytes(auth)
    # Unmodified-code baseline with the same packaging/auth for boot comparison.
    baseline, baseline_report = make_fself(src_path, Path(sdk), self_auth=auth_path)
    baseline_target = output / 'boot-baseline' / 'bin' / 'missionorder.self'
    baseline_target.parent.mkdir(parents=True, exist_ok=True)
    baseline_target.write_bytes(baseline)
    (output / 'boot-baseline' / 'self_auth.bin').write_bytes(auth)
    manifest = dict(
        title_id='PCSE00789', version='01.01',
        source='bin/missionorder.self.elf', source_sha256=MISSIONORDER_SHA256,
        patched_elf_sha256=sha(bytes(patched)),
        self_auth=dict(sha256=sha(auth), program_authority_id=f'0x{authority:016x}'),
        patches=records,
        reverse_check=True,
        relocation_check=relocation_report,
        menu=menu_report,
        fself=dict(path=str(target.relative_to(output)), **report),
        boot_baseline=dict(path=str(baseline_target.relative_to(output)), **baseline_report),
        runtime_verified=False,
        notes=[
            'EBOOT survival chains are stored in mission.kst rows (+0x102/+0x110/+0x112); no EBOOT patch required.',
            'Seventh UI row Custom Missions opens the existing type-2/category-7 bucket directly; no new KST type.',
            'Extras excludes category 7; stock source_code_text labels are not rewritten.',
            'The zero-count guard retains positive allocation/null assertions.',
            'All edits avoid PT_SCE_RELA writes; injected code is PC-relative within extended segment 0.',
            'Deploy fself/bin/missionorder.self to ux0:rePatch/PCSE00789/bin/missionorder.self and self_auth.bin to ux0:rePatch/PCSE00789/self_auth.bin.',
        ],
    )
    (output / 'patches.json').write_text(json.dumps(manifest, indent=2) + '\n')
    guide = TOOLS.parent / 'research' / 'PSVITA' / 'PATCHES.md'
    if guide.exists():
        # Also works when this directory is copied outside the full package.
        text = guide.read_text().replace('[changelog](../../changelog.md)',
                                         '`changelog.md` in the distribution root')
        (output / 'PATCHES.md').write_text(text)
    print(f'Built PCSE00789 missionorder patch in {output}')
    print(f'FSELF authority 0x{authority:016x}; source {MISSIONORDER_SHA256[:16]}...; output {report["output_sha256"][:16]}...')
    return manifest


def patch_module(source, work):
    """Build from exact stock bytes, with relocation and complete reverse guards."""
    if sha(source) != MISSIONORDER_SHA256:
        raise ValueError('missionorder source SHA-256 mismatch')
    payload, symbols = assemble(work)
    edits = PATCHES + menu_patches(symbols)
    relocation_report = verify_patch_relocations(source, edits + (
        (PAYLOAD_VA, bytes(len(payload)), payload, 'new code within unused text VA tail'),))
    patched = bytearray(source)
    records = []
    for address, expected, replacement, why in edits:
        offset = executable_offset(patched, address, len(expected))
        actual = bytes(patched[offset:offset + len(expected)])
        if actual != expected:
            raise ValueError(f'{address:#x}: expected {expected.hex()}, got {actual.hex()}')
        patched[offset:offset + len(expected)] = replacement
        records.append(dict(address=hex(address), offset=offset, before=expected.hex(),
                             after=replacement.hex(), description=why))
    patched = extend_text(patched, payload)
    restored = reverse_text(patched)
    for r in records:
        restored[r['offset']:r['offset'] + len(bytes.fromhex(r['before']))] = \
            bytes.fromhex(r['before'])
    if bytes(restored) != source:
        raise ValueError('reverse patch check failed')
    return patched, records, relocation_report, dict(
        top_level_rows=7, custom_ui_type=6, parser_type=2, parser_category=7,
        payload_va=hex(PAYLOAD_VA), payload_size=len(payload), payload_sha256=sha(payload),
        symbols={name: hex(address) for name, address in symbols.items()},
        new_loader_relocations=0, stock_load_vas_preserved=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--input-root', type=Path,
                        default=Path('/storage/emulated/0/GE2RB/PCSE00789_FAGDEC'))
    parser.add_argument('--output', type=Path,
                        default=Path('/storage/emulated/0/GEB_TOOLS/GE2RBMission/patches/PCSE00789/01.01'))
    parser.add_argument('--sdk', type=Path,
                        default=Path(os.environ.get('VITASDK', str(Path.home() / 'vitasdk'))))
    parser.add_argument('--self-auth', type=Path,
                        help='FAGDec base-game self_auth.bin (defaults to input-root/self_auth.bin)')
    args = parser.parse_args()
    build(args.input_root, args.output, args.sdk, args.self_auth)


if __name__ == '__main__':
    main()
