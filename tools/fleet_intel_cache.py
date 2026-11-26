"""Discovery report and test fixture for feature fleet_intel_cache (bit 2^29). Static only; the game is never launched.

    python tools/fleet_intel_cache.py --exe <stellaris.exe> --expected-sha256 <hash> --output <report.json>
    python tools/fleet_intel_cache.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json
                                      --output research/private/<id>

The idea is adopted from stellaris-engine-fixes by Anodarai (MIT, https://github.com/Anodarai/stellaris-engine-fixes,
`fast_intel_lookup`). Fleet automation's shortest-path search asks, for each fleet in each system it expands, the
searching country's intel on the fleet's owner there. The lookup scans the country's relations for the owner and then
its per-system intel list: two linear scans per call. The rules below are this project's own, checked on the
executable:

- The lookup is the one unwind-described routine under 512 bytes that steps 0x70-byte relation entries
  (`imul r8, rax, 0x70`), 0x28-byte system entries (`add rdx, 0x28`) and 0x18-byte sub-entries (`add r9, 0x18`), and
  makes one virtual call. Every offset, global and callee it uses is read from its instructions in order (LOOKUP_SHAPE).
- A search is a direct callee at a call that passes six arguments right after loading the lookup's own country
  database global, from which the lookup is reached within five levels of direct calls. Fleet automation's routine is
  the one routine holding more than one such call (it tries two searches, template copies of one shortest-path search);
  its callees are the searches scoped. Qualifying calls elsewhere are listed in the evidence and not scoped.

The fixture fleet_intel_cache.bin holds the lookup with its external references, from the reviewed manifest only.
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

FEATURE_BIT = 2**29
HEX = r'(0x[0-9a-f]+|\d+)'
# The lookup, instruction by instruction: (mnemonic, operand regex). Named groups are the layout values.
LOOKUP_SHAPE = [
    ('mov', r'qword ptr \[rsp \+ 8\], rbx'), ('mov', r'qword ptr \[rsp \+ 0x10\], rsi'),
    ('mov', r'qword ptr \[rsp \+ 0x18\], rdi'), ('push', r'r14'), ('sub', r'rsp, 0x20'),
    ('mov', rf'rax, qword ptr \[rcx \+ (?P<self_object>{HEX})\]'), ('mov', r'ebx, r8d'), ('mov', r'edi, edx'),
    ('mov', r'rsi, rcx'), ('cmp', rf'r8d, dword ptr \[rax \+ (?P<self_id>{HEX})\]'), ('jne', r'.*'),
    ('lea', r'r14, \[rip \+ (?P<self_relation>.*)\]'), ('jmp', r'.*'),
    ('mov', rf'rdx, qword ptr \[rcx \+ (?P<relations_data>{HEX})\]'),
    ('movsxd', rf'rax, dword ptr \[rcx \+ (?P<relations_count>{HEX})\]'), ('imul', r'r8, rax, 0x70'), ('add', r'r8, rdx'),
    ('cmp', r'rdx, r8'), ('je', r'.*'), ('nop', r'.*'), ('cmp', r'dword ptr \[rdx\], ebx'), ('je', r'.*'),
    ('add', r'rdx, 0x70'), ('cmp', r'rdx, r8'), ('jne', r'.*'), ('cmp', r'rdx, r8'),
    ('lea', rf'r14, \[rdx \+ (?P<relation_object>{HEX})\]'), ('cmove', r'r14, qword ptr \[rip \+ (?P<default_relation>.*)\]'),
    ('mov', r'rax, qword ptr \[r14\]'), ('mov', r'rcx, r14'), ('call', rf'qword ptr \[rax \+ (?P<relation_check_slot>{HEX})\]'),
    ('test', r'al, al'), ('je', r'.*'), ('mov', rf'eax, dword ptr \[r14 \+ (?P<relation_flags>{HEX})\]'),
    ('shr', rf'rax, (?P<shared_bit>{HEX})'), ('test', r'al, 1'), ('je', r'.*'),
    ('mov', r'rdx, qword ptr \[rip \+ (?P<country_db>.*)\]'), ('test', r'rdx, rdx'), ('je', r'.*'), ('mov', r'eax, ebx'),
    ('and', r'eax, 0xffffff'), ('cmp', rf'eax, dword ptr \[rdx \+ (?P<db_count>{HEX})\]'), ('jae', r'.*'), ('mov', r'ecx, eax'),
    ('mov', rf'rax, qword ptr \[rdx \+ (?P<db_entries>{HEX})\]'), ('add', r'rcx, rcx'),
    ('mov', r'rcx, qword ptr \[rax \+ rcx\*8 \+ 8\]'), ('test', r'rcx, rcx'), ('je', r'.*'),
    ('cmp', rf'dword ptr \[rcx \+ (?P<country_id>{HEX})\], ebx'), ('je', r'.*'),
    ('mov', r'rcx, qword ptr \[rip \+ (?P<null_country>.*)\]'), ('add', rf'rcx, (?P<owner_intel>{HEX})'), ('mov', r'edx, edi'),
    ('call', r'(?P<hash_find>0x[0-9a-f]+)'), ('jmp', r'.*'),
    ('cmp', rf'dword ptr \[rsi \+ (?P<no_own_intel>{HEX})\], 0'), ('jne', r'.*'), ('mov', r'rcx, rsi'),
    ('call', r'(?P<own_intel_expired>0x[0-9a-f]+)'), ('test', r'al, al'), ('jne', r'.*'),
    ('movsxd', rf'rax, dword ptr \[rsi \+ (?P<systems_count>{HEX})\]'), ('mov', rf'rdx, qword ptr \[rsi \+ (?P<systems_data>{HEX})\]'),
    ('lea', r'rcx, \[rax \+ rax\*4\]'), ('lea', r'rax, \[rdx \+ rcx\*8\]'), ('cmp', r'rdx, rax'), ('je', r'.*'), ('nop', r'.*'),
    ('cmp', rf'dword ptr \[rdx \+ (?P<system_key>{HEX})\], edi'), ('je', r'.*'), ('add', r'rdx, 0x28'), ('cmp', r'rdx, rax'),
    ('jne', r'.*'), ('xor', r'eax, eax'),
    ('mov', r'rbx, qword ptr \[rsp \+ 0x30\]'), ('mov', r'rsi, qword ptr \[rsp \+ 0x38\]'), ('mov', r'rdi, qword ptr \[rsp \+ 0x40\]'),
    ('add', r'rsp, 0x20'), ('pop', r'r14'), ('ret', r''), ('test', r'rdx, rdx'), ('je', r'.*'),
    ('movsxd', rf'rax, dword ptr \[rdx \+ (?P<subs_count>{HEX})\]'), ('xor', r'r8d, r8d'),
    ('mov', rf'r9, qword ptr \[rdx \+ (?P<subs_data>{HEX})\]'), ('lea', r'rcx, \[rax \+ rax\*2\]'), ('lea', r'rax, \[r9 \+ rcx\*8\]'),
    ('cmp', r'r9, rax'), ('je', r'.*'), ('nop', r'.*'), ('nop', r'.*'),
    ('cmp', rf'r8d, dword ptr \[r9 \+ (?P<sub_value>{HEX})\]'), ('cmovl', rf'r8d, dword ptr \[r9 \+ (?P<sub_value_again>{HEX})\]'),
    ('add', r'r9, 0x18'), ('cmp', r'r9, rax'), ('jne', r'.*'), ('mov', r'eax, r8d'), ('jmp', r'.*'),
]
RIP_FIELDS = ('self_relation', 'default_relation', 'country_db', 'null_country')
CALL_FIELDS = ('hash_find', 'own_intel_expired')


def describe(binary, rva):
    size = kernel_size(binary, rva)
    code = binary.read(rva, size)
    return dict(rva=hex(rva), size=size, sha256=hashlib.sha256(code).hexdigest(),
                externals=[dict(kind=k, offset=hex(o), target=hex(t)) for k, o, t in externals(binary, code, rva)])


def lookup_candidates(binary):
    found = []
    for start, end in binary.functions:
        size = end - start
        if not 256 <= size < 512:
            continue
        code = binary.read(start, size)
        if b'\x4c\x6b\xc0\x70' in code and b'\x48\x83\xc2\x28' in code and b'\x49\x83\xc1\x18' in code and \
                code.count(b'\xff\x50') == 1:
            found.append(start)
    return found


def read_layout(binary, rva):
    size = kernel_size(binary, rva)
    instructions = list(binary.cs.disasm(binary.read(rva, size), rva))
    if len(instructions) != len(LOOKUP_SHAPE):
        raise SystemExit(f'lookup {rva:#x}: {len(instructions)} instructions, the shape has {len(LOOKUP_SHAPE)}')
    layout = {}
    for ins, (mnemonic, operands) in zip(instructions, LOOKUP_SHAPE):
        match = re.fullmatch(operands, ins.op_str)
        if ins.mnemonic != mnemonic or not match:
            raise SystemExit(f'lookup {ins.address:#x}: {ins.mnemonic} {ins.op_str} is not {mnemonic} {operands}')
        for name, value in match.groupdict().items():
            if name in RIP_FIELDS:
                layout[name] = ins.address + ins.size + int(value, 0)
            elif name in CALL_FIELDS:
                layout[name] = int(value, 16)
            else:
                layout[name] = int(value, 0)
    if layout.pop('sub_value_again') != layout['sub_value']:
        raise SystemExit('lookup: cmovl reads another field than the cmp')
    if layout['shared_bit'] > 31:
        raise SystemExit('lookup: the shared-intel bit is outside the flags dword')
    return layout


def reaches(binary, start, goal, levels):
    seen, frontier = {start}, [start]
    for _ in range(levels):
        nxt = []
        for routine in frontier:
            try:
                begin, size = routine_of(binary, routine)
            except SystemExit:
                continue
            for i in binary.cs.disasm(binary.read(begin, size), begin):
                if i.mnemonic in ('call', 'jmp') and i.operands and i.operands[0].type == capstone.CS_OP_IMM:
                    target = i.operands[0].imm
                    if target == goal:
                        return True
                    if not begin <= target < begin + size and target not in seen:
                        seen.add(target)
                        nxt.append(target)
        frontier = nxt
    return False


def search_site(binary, text_rva, text, country_db, lookup):
    """The call sites that pass six arguments ([rsp+0x20] and [rsp+0x28] stored, no [rsp+0x38]) within 0x40 bytes after
    a load of the country database global, to a routine that reaches the lookup within five levels."""
    sites = []
    for m in re.finditer(rb'\x4c\x8b\x05|\x48\x8b\x05|\x48\x8b\x15|\x4c\x8b\x0d|\x48\x8b\x0d', text):
        at = text_rva + m.start()
        if at + 7 + struct.unpack_from('<i', text, m.start() + 3)[0] != country_db:
            continue
        window = list(binary.cs.disasm(binary.read(at, 0x80), at))
        stored = set()
        for i in window:
            if i.mnemonic == 'mov' and i.op_str.startswith('qword ptr [rsp + '):
                stored.add(i.op_str.split('[rsp + ')[1].split(']')[0])
            if i.mnemonic == 'call' and i.operands[0].type == capstone.CS_OP_IMM:
                if {'0x20', '0x28'} <= stored and '0x38' not in stored and reaches(binary, i.operands[0].imm, lookup, 5):
                    sites.append((i.address, i.operands[0].imm))
                break
    return sites


def fixture(binary, manifest_path, output):
    """fleet_intel_cache.bin: b'SMTFIC01'; size, external count, the lookup's bytes, then (kind, offset, displacement
    offset, target) per external."""
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    routine = manifest['fleet_intel_cache']['lookup']
    rva, size = int(routine['rva'], 16), routine['size']
    code = binary.read(rva, size)
    if len(code) != size or hashlib.sha256(code).hexdigest() != routine['sha256']:
        raise SystemExit('lookup: bytes differ from the reviewed manifest')
    if externals(binary, code, rva) != [(e['kind'], int(e['offset'], 16), int(e['target'], 16)) for e in routine['externals']]:
        raise SystemExit('lookup: external references differ from the manifest')
    records = external_records(binary, code, rva)
    data = bytearray(b'SMTFIC01') + struct.pack('<II', size, len(records)) + code
    for kind, offset, disp, target in records:
        data += struct.pack('<IIIQ', kind, offset, disp, target)
    output.mkdir(parents=True, exist_ok=True)
    (output / 'fleet_intel_cache.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='fleet_intel_cache.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'fleet_intel_cache_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print('Wrote fleet_intel_cache.bin; game was not launched')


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
    candidates = lookup_candidates(binary)
    if len(candidates) != 1:
        raise SystemExit(f'lookup: {len(candidates)} candidate routines {[hex(c) for c in candidates]} (expected 1)')
    lookup = candidates[0]
    layout = read_layout(binary, lookup)
    text_rva, text = text_section(binary)
    sites = search_site(binary, text_rva, text, layout['country_db'], lookup)
    by_routine = {}
    for site, search in sites:
        by_routine.setdefault(binary.enclosing(site)[0], []).append((site, search))
    automation = [r for r, calls in by_routine.items() if len(calls) > 1]
    if len(automation) != 1:
        raise SystemExit(f'search: {len(automation)} routines hold several qualifying calls (expected 1)')
    scoped = by_routine[automation[0]]
    searches = sorted({search for _, search in scoped})
    elsewhere = [(s, t) for s, t in sites if (s, t) not in scoped]
    report = dict(executable_sha256=binary.sha256, game_launched=False, status='discovery report, not a manifest',
                  fleet_intel_cache=dict(lookup=describe(binary, lookup), searches=[describe(binary, s) for s in searches],
                                         **{k: hex(v) for k, v in layout.items()},
                                         evidence=dict(automation=hex(automation[0]), search_call_sites=[hex(s) for s, _ in scoped],
                                                       search_arguments=6, reach_levels=5,
                                                       not_scoped=[dict(call_site=hex(s), search=hex(t)) for s, t in elsewhere])))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'lookup {lookup:#x}, searches {[hex(s) for s in searches]} (from {automation[0]:#x}); layout ' +
          ', '.join(f'{k}={v:#x}' for k, v in layout.items()) + f'; wrote {args.output}')


if __name__ == '__main__':
    main()
