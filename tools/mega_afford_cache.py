"""Discovery report and test fixture for feature mega_afford_cache (bit 2^27). Static only; the game is never launched.

    python tools/mega_afford_cache.py --exe <stellaris.exe> --expected-sha256 <hash> --output <report.json>
    python tools/mega_afford_cache.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json
                                      --output research/private/<id>

The idea is adopted from stellaris-engine-fixes by Anodarai (MIT, https://github.com/Anodarai/stellaris-engine-fixes,
`mega_afford_cache`). The rules below are this project's own, checked on the executable:

- CanAfford(type, country, why) is the one routine under 512 bytes that builds the type's cost with
  `mov r8d, 100000 ; xor r9d, r9d ; call` and then makes two virtual calls on the country's resource object, slots
  +0x88 and +0xb8. Its callers are listed (CanQueue and one more).
- FindBestPositionForMegaStructure is the one routine that seeds its CCrudeRandom with the constants 0x4ad685b3 and
  0x5ea6ba9f within its first 0x80 bytes, and whose direct calls reach CanAfford through CanQueue within three levels.
- Its one caller passes seven arguments: four in registers, three stored at [rsp+0x20], [rsp+0x28] and [rsp+0x30]
  right before the call. The hook forwards seven.

The fixture mega_afford_cache.bin holds both routines with their external references, from the reviewed manifest only.
"""
import argparse
import hashlib
import json
import re
import struct
from pathlib import Path

import capstone

from binary_query import Binary
from code_patches import external_records, routine_of, text_section
from extract_test_kernels import externals
from fleet_kernels import kernel_size

FEATURE_BIT = 2**27
COST_CALL = re.compile(rb'\x41\xb8\xa0\x86\x01\x00\x45\x33\xc9\xe8', re.S)
SEED_A, SEED_B = b'\xb3\x85\xd6\x4a', b'\x41\xba\x9f\xba\xa6\x5e'


def describe(binary, rva):
    size = kernel_size(binary, rva)
    code = binary.read(rva, size)
    return dict(rva=hex(rva), size=size, sha256=hashlib.sha256(code).hexdigest(),
                externals=[dict(kind=k, offset=hex(o), target=hex(t)) for k, o, t in externals(binary, code, rva)])


def direct_calls(binary, rva):
    try:
        size = kernel_size(binary, rva)
    except SystemExit:
        return []
    return [i.operands[0].imm for i in binary.cs.disasm(binary.read(rva, size), rva)
            if i.mnemonic in ('call', 'jmp') and i.operands and i.operands[0].type == capstone.CS_OP_IMM
            and not rva <= i.operands[0].imm < rva + size]


def callers(text_rva, text, target):
    found = []
    for m in re.finditer(rb'\xe8', text):
        i = m.start()
        if i + 5 <= len(text) and text_rva + i + 5 + struct.unpack_from('<i', text, i + 1)[0] == target:
            found.append(text_rva + i)
    return found


def routine_at(binary, rva):
    """(start, size) of the unwind-described routine holding rva, or None for code outside any."""
    return routine_of(binary, rva) if binary.enclosing(rva) else None


def can_afford(binary, text_rva, text):
    found = set()
    for m in COST_CALL.finditer(text):
        span = routine_at(binary, text_rva + m.start())
        if not span:
            continue
        start, size = span
        code = binary.read(start, size)
        if size < 512 and b'\xff\x90\x88\x00\x00\x00' in code and b'\xff\x90\xb8\x00\x00\x00' in code:
            found.add(start)
    if len(found) != 1:
        raise SystemExit(f'CanAfford: {len(found)} candidate routines (expected 1)')
    return found.pop()


def find_best(binary, text_rva, text, afford):
    found = set()
    for m in re.finditer(re.escape(SEED_A), text):
        span = routine_at(binary, text_rva + m.start())
        if not span:
            continue
        start = span[0]
        head = binary.read(start, 0x80)
        if SEED_A in head and SEED_B in head:
            found.add(start)
    if len(found) != 1:
        raise SystemExit(f'FindBestPosition: {len(found)} routines seed with both constants (expected 1)')
    best = found.pop()
    parent, frontier = {best: None}, [best]
    for _ in range(3):
        frontier = [c for f in frontier for c in direct_calls(binary, f) if c not in parent and not parent.update({c: f})]
    if afford not in parent:
        raise SystemExit('FindBestPosition: CanAfford is not reached within three levels of direct calls')
    chain = [afford]
    while parent[chain[-1]] is not None:
        chain.append(parent[chain[-1]])
    return best, [hex(r) for r in reversed(chain)]


def seven_arguments(binary, site):
    """The three stack arguments stored right before the call, and no fourth."""
    before = list(binary.cs.disasm(binary.read(site - 0x30, 0x30), site - 0x30))
    stores = {i.op_str.split('[rsp + ')[1].split(']')[0] for i in before
              if i.mnemonic == 'mov' and i.op_str.startswith(('qword ptr [rsp + ', 'dword ptr [rsp + '))}
    if not {'0x20', '0x28', '0x30'} <= stores or '0x38' in stores:
        raise SystemExit(f'FindBestPosition call at {site:#x}: not seven arguments ({sorted(stores)})')


def fixture(binary, manifest_path, output):
    """mega_afford_cache.bin: b'SMTMAC01'; per routine (can_afford, find_best): size, external count, the bytes, then
    (kind, offset, displacement offset, target) per external."""
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    data = bytearray(b'SMTMAC01')
    for name in ('can_afford', 'find_best'):
        routine = manifest['mega_afford_cache'][name]
        rva, size = int(routine['rva'], 16), routine['size']
        code = binary.read(rva, size)
        if len(code) != size or hashlib.sha256(code).hexdigest() != routine['sha256']:
            raise SystemExit(f'{name}: bytes differ from the reviewed manifest')
        if externals(binary, code, rva) != [(e['kind'], int(e['offset'], 16), int(e['target'], 16)) for e in routine['externals']]:
            raise SystemExit(f'{name}: external references differ from the manifest')
        records = external_records(binary, code, rva)
        data += struct.pack('<II', size, len(records)) + code
        for kind, offset, disp, target in records:
            data += struct.pack('<IIIQ', kind, offset, disp, target)
    output.mkdir(parents=True, exist_ok=True)
    (output / 'mega_afford_cache.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='mega_afford_cache.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'mega_afford_cache_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print('Wrote mega_afford_cache.bin; game was not launched')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', required=True)
    parser.add_argument('--expected-sha256')
    parser.add_argument('--fixture', type=Path)
    parser.add_argument('--output', required=True, type=Path)
    args = parser.parse_args()
    expected = args.expected_sha256
    if args.fixture:
        expected = json.loads(args.fixture.read_text(encoding='utf-8'))['executable']['sha256']
    if not expected:
        parser.error('supply --expected-sha256 or --fixture')
    try:
        binary = Binary(args.exe, expected_sha256=expected)
    except ValueError as error:
        raise SystemExit(str(error))
    if args.fixture:
        fixture(binary, args.fixture, args.output)
        return
    text_rva, text = text_section(binary)
    afford = can_afford(binary, text_rva, text)
    best, chain = find_best(binary, text_rva, text, afford)
    best_callers = callers(text_rva, text, best)
    if len(best_callers) != 1:
        raise SystemExit(f'FindBestPosition: {len(best_callers)} call sites (expected 1)')
    seven_arguments(binary, best_callers[0])
    report = dict(executable_sha256=binary.sha256, game_launched=False, status='discovery report, not a manifest',
                  mega_afford_cache=dict(can_afford=describe(binary, afford), find_best=describe(binary, best),
                                         evidence=dict(call_chain=chain, find_best_call_site=hex(best_callers[0]),
                                                       can_afford_call_sites=[hex(c) for c in callers(text_rva, text, afford)],
                                                       find_best_arguments=7)))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'CanAfford {afford:#x}, FindBestPosition {best:#x} (chain {" -> ".join(chain)}); wrote {args.output}')


if __name__ == '__main__':
    main()
