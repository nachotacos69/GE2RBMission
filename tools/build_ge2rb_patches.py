#!/usr/bin/env python3
"""Build guarded PCSE00789 executable patches (missionorder FSELF) on the host.

PCSE00789 stores Survival continuation chains in the mission.kst row itself
(row +0x102 16-entry ID list, +0x110 count, +0x112 flag, read by
getSurvivalDBMissionCntx / survivalDBSetupMission in EBOOT), so no EBOOT
survival dispatcher patch is needed.  The only executable change here lets
Mission Order's update_mission_array_task accept an empty category bucket
(zero missions) instead of asserting.  The unused category-7 label
(source_code_text row 1096, "Category 6") is patched to "Custom Missions" in
the resource compiler output (god_game.res -> source_code_text.tr2).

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

MISSIONORDER_SHA256 = '82c8a95c5f36a5f5eb4d0b47424f3cae85c99677943a72fc749de7fa64156de1'
SELF_AUTH_SHA256 = 'a0e9428a03db4362f998a069650aea087eb001c2e04195b4589228fd13f0b7f8'
# Thumb-2 conditional branches in update_mission_array_task (FUN_8101e41e):
#   count <= 0 assert, calloc(0) null assert, null-array assert.
PATCHES = (
    (0x8101e4cc, bytes.fromhex('18dc'), bytes.fromhex('18e0'),
     'skip mission_num<=0 assert (unconditional branch to 0x8101e500)'),
    (0x8101e54c, bytes.fromhex('08d1'), bytes.fromhex('08e0'),
     'skip zero-size allocation null assert'),
    (0x8101e632, bytes.fromhex('08d1'), bytes.fromhex('08e0'),
     'allow null mission array when mission_num==0'),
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
    patched = bytearray(source)
    records = []
    for address, expected, replacement, why in PATCHES:
        offset = executable_offset(patched, address, len(expected))
        actual = bytes(patched[offset:offset + len(expected)])
        if actual != expected:
            raise ValueError(f'{address:#x}: expected {expected.hex()}, got {actual.hex()}')
        patched[offset:offset + len(expected)] = replacement
        records.append(dict(address=hex(address), offset=offset, before=expected.hex(),
                            after=replacement.hex(), description=why))
    restored = bytearray(patched)
    for r in records:
        restored[r['offset']:r['offset'] + len(bytes.fromhex(r['before']))] = \
            bytes.fromhex(r['before'])
    if bytes(restored) != source:
        raise ValueError('reverse patch check failed')

    output = Path(output)
    output.mkdir(parents=True, exist_ok=True)
    work = TOOLS.parent / 'build' / 'vita' / 'ge2rb-patches'
    work.mkdir(parents=True, exist_ok=True)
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
        fself=dict(path=str(target.relative_to(output)), **report),
        boot_baseline=dict(path=str(baseline_target.relative_to(output)), **baseline_report),
        runtime_verified=False,
        notes=[
            'EBOOT survival chains are stored in mission.kst rows (+0x102/+0x110/+0x112); no EBOOT patch required.',
            'Custom category label is patched in source_code_text.tr2 by the resource compiler.',
            'Deploy fself/bin/missionorder.self to ux0:rePatch/PCSE00789/bin/missionorder.self and self_auth.bin to ux0:rePatch/PCSE00789/self_auth.bin.',
        ],
    )
    (output / 'patches.json').write_text(json.dumps(manifest, indent=2) + '\n')
    guide = TOOLS.parent / 'research' / 'PSVITA' / 'PATCHES.md'
    if guide.exists():
        (output / 'PATCHES.md').write_bytes(guide.read_bytes())
    print(f'Built PCSE00789 missionorder patch in {output}')
    print(f'FSELF authority 0x{authority:016x}; source {MISSIONORDER_SHA256[:16]}...; output {report["output_sha256"][:16]}...')
    return manifest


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
