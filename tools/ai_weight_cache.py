"""Check the AI weight cache of one reviewed build against the executable, and extract the test fixture (Caspar,
feature ai_weight_cache; adopted from stellaris-perf by Yidhar, MIT). Static only; never runs the game.

    python tools/ai_weight_cache.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json
                                    [--output research/private/<id>/ai_weight_cache_verification.json]
    python tools/ai_weight_cache.py --exe <stellaris.exe> --manifest <manifest.json> --fixture research/private/<id>

The feature remembers a scripted weight's factor per (weight, scope) for the length of one country AI update
(src/ai_weight_cache.hpp). This tool checks, from the instructions:

- the weight routine writes the weight's 8-byte base at `weight_base` to its second argument, hands that argument and
  its third, the scope, to the virtual at table offset `modifier_slot` of every modifier in the list at
  `weight_modifiers` / `weight_modifier_count`, and returns its second argument. It stores nothing else and calls
  nothing else, so its whole result is the 8 bytes it leaves there;
- the country AI update is the routine the weekly AI feature recorded, and it leaves by a jump to that feature's
  planner;
- the scope constructor stores the scope table at the object's start and writes every byte of the identity fields,
  `scope_identity_size` bytes at `scope_identity`, and nothing else between them and the links; it points the three
  links at `scope_root`, `scope_from` and `scope_previous` to the object itself; it clears the saved-targets pointer at
  `scope_targets`; and it builds the parameter array whose count is the double word at `scope_parameter_count`.

Exit code 0 when every fact holds, 1 with the first that does not. The fixture ai_weight_cache.bin holds the three
routines with their external references; the test runs them.
"""
import argparse
import hashlib
import json
import re
import struct
from pathlib import Path

import capstone
from capstone import x86

from binary_query import Binary
from code_patches import external_records
from extract_test_kernels import externals

ROUTINES = ('weight_factor', 'country_update', 'scope_constructor')
# The engine's array object: its data pointer, capacity and count sit at these offsets inside it.
ARRAY_DATA, ARRAY_CAPACITY, ARRAY_COUNT = 8, 0x10, 0x14
STACK = (x86.X86_REG_RSP, x86.X86_REG_RBP)


def fail(message):
    raise SystemExit(f'ai_weight_cache: {message}')


def number(section, key):
    return int(section[key], 16)


def load_routine(binary, name, routine):
    rva, size = int(routine['rva'], 16), routine['size']
    code = binary.read(rva, size)
    if len(code) != size or hashlib.sha256(code).hexdigest() != routine['sha256']:
        fail(f'{name}: bytes differ from the reviewed manifest')
    if externals(binary, code, rva) != [(e['kind'], int(e['offset'], 16), int(e['target'], 16)) for e in routine['externals']]:
        fail(f'{name}: external references differ from the manifest')
    return rva, code


def text(ins):
    return f'{ins.mnemonic} {ins.op_str}'


def need(lines, pattern, what):
    for n, line in enumerate(lines):
        if re.fullmatch(pattern, line):
            return n
    fail(f'{what}: no instruction matches {pattern}')


def check_weight(binary, section, facts):
    rva, code = load_routine(binary, 'weight_factor', section['weight_factor'])
    listing = list(binary.cs.disasm(code, rva))
    lines = [text(i) for i in listing]
    base, modifiers, count, slot = (number(section, key) for key in ('weight_base', 'weight_modifiers', 'weight_modifier_count', 'modifier_slot'))
    need(lines, rf'mov rax, qword ptr \[rcx \+ {base:#x}\]', 'weight_factor')
    need(lines, r'mov qword ptr \[rdx\], rax', 'weight_factor')
    out = re.fullmatch(r'mov (r\w+), rdx', lines[need(lines, r'mov r\w+, rdx', 'weight_factor')]).group(1)
    scope = re.fullmatch(r'mov (r\w+), r8', lines[need(lines, r'mov r\w+, r8', 'weight_factor')]).group(1)
    need(lines, rf'mov r\w+, qword ptr \[rcx \+ {modifiers:#x}\]', 'weight_factor')
    need(lines, rf'movsxd rax, dword ptr \[rcx \+ {count:#x}\]', 'weight_factor')
    calls = [n for n, ins in enumerate(listing) if ins.mnemonic == 'call']
    if len(calls) != 1 or lines[calls[0]] != f'call qword ptr [rax + {slot:#x}]':
        fail('weight_factor: its one call must be the modifier virtual')
    arguments = lines[calls[0] - 4:calls[0]]
    if f'mov r8, {scope}' not in arguments or f'mov rdx, {out}' not in arguments or 'mov rax, qword ptr [rcx]' not in arguments:
        fail('weight_factor: a modifier is not given the routine\'s second and third arguments')
    need(lines, r'add r\w+, 8', 'weight_factor')
    need(lines, rf'mov rax, {out}', 'weight_factor')
    stores = [ins for ins in listing for op in ins.operands
              if op.type == capstone.CS_OP_MEM and op.access & capstone.CS_AC_WRITE and op.mem.base not in STACK]
    if [text(ins) for ins in stores] != ['mov qword ptr [rdx], rax']:
        fail('weight_factor: it stores something beside the base factor')
    facts.append(f'weight_factor: 8-byte base at {base:#x} written to the second argument, then each modifier of the list at '
                 f'{modifiers:#x} (count {count:#x}) through virtual {slot:#x}; returns the second argument; no other store or call')


def check_update(manifest, section, facts):
    weekly = manifest.get('weekly_ai', {})
    recorded = weekly.get('country_update', {})
    if recorded.get('rva') != section['country_update']['rva'] or recorded.get('sha256') != section['country_update']['sha256']:
        fail('country_update is not the routine the weekly AI feature recorded')
    planner = int(weekly['planner']['rva'], 16)
    jumps = [e for e in section['country_update']['externals'] if e['kind'] == 'jump']
    if len(jumps) != 1 or int(jumps[0]['target'], 16) != planner:
        fail('country_update does not leave by one jump to the planner')
    facts.append(f'country_update: the weekly AI feature\'s country update, leaving by a jump to the planner {planner:#x}')


def check_scope(binary, section, facts):
    rva, code = load_routine(binary, 'scope_constructor', section['scope_constructor'])
    listing = list(binary.cs.disasm(code, rva))
    lines = [text(i) for i in listing]
    this = re.fullmatch(r'mov (r\w+), rcx', lines[need(lines, r'mov r\w+, rcx', 'scope_constructor')]).group(1)
    table = number(section, 'scope_table')
    loads = {m.group(1): ins.address + ins.size + ins.operands[1].mem.disp for ins in listing
             for m in [re.fullmatch(r'lea (r\w+), \[rip [+-] 0x[0-9a-f]+\]', text(ins))] if m}
    first = need(lines, rf'mov qword ptr \[{this}\], (r\w+)', 'scope_constructor')
    register = re.fullmatch(rf'mov qword ptr \[{this}\], (r\w+)', lines[first]).group(1)
    held = [ins.address + ins.size + ins.operands[1].mem.disp for ins in listing[:first]
            if re.fullmatch(rf'lea {register}, \[rip [+-] 0x[0-9a-f]+\]', text(ins))]
    if not held or held[-1] != table or not loads:
        fail(f'scope_constructor: the object does not start with the scope table {table:#x}')
    # Every store into the object: offset -> (size in bytes, source).
    stores = {}
    for ins in listing:
        match = re.fullmatch(rf'mov (byte|dword|qword) ptr \[{this}(?: \+ (0x[0-9a-f]+|\d+))?\], (.+)', text(ins))
        if match:
            offset = int(match.group(2), 0) if match.group(2) else 0
            stores[offset] = ({'byte': 1, 'dword': 4, 'qword': 8}[match.group(1)], match.group(3))
    identity, size = number(section, 'scope_identity'), number(section, 'scope_identity_size')
    links = [number(section, key) for key in ('scope_root', 'scope_from', 'scope_previous')]
    covered = set()
    for offset, (width, _) in stores.items():
        if identity <= offset < min(links):
            covered.update(range(offset, offset + width))
    if covered != set(range(identity, identity + size)):
        fail(f'scope_constructor: the stores before the links do not cover exactly {size:#x} identity bytes at {identity:#x}')
    if len(set(links)) != 3 or any(stores.get(link) != (8, this) for link in links):
        fail('scope_constructor: the three links are not set to the object itself')
    targets = number(section, 'scope_targets')
    zero = {m.group(1) for line in lines for m in [re.fullmatch(r'xor (e\w+), \1', line)] if m}
    zero_registers = {'r' + name[1:] for name in zero} | zero
    if targets not in stores or stores[targets][0] != 8 or stores[targets][1] not in zero_registers:
        fail(f'scope_constructor: the saved-targets pointer at {targets:#x} is not cleared')
    count = number(section, 'scope_parameter_count')
    array = count - ARRAY_COUNT
    if stores.get(array + ARRAY_CAPACITY, (0, ''))[0] != 8 or not re.fullmatch(r'\d+|0x[0-9a-f]+', stores[array + ARRAY_CAPACITY][1]) or \
            int(stores[array + ARRAY_CAPACITY][1], 0) >> 32 or array + ARRAY_DATA not in stores or array not in stores:
        fail(f'scope_constructor: no empty array is built whose count is the double word at {count:#x}')
    inline = need(lines, rf'lea (r\w+), \[{this} \+ 0x[0-9a-f]+\]', 'scope_constructor')
    if stores[array + ARRAY_DATA][1] != re.fullmatch(rf'lea (r\w+), .*', lines[inline]).group(1):
        fail('scope_constructor: the parameter array does not start on the object\'s own storage')
    facts.append(f'scope_constructor: table {table:#x} at the start; identity {size:#x} bytes at {identity:#x}; links at '
                 f'{links[0]:#x}, {links[1]:#x}, {links[2]:#x} to itself; saved targets at {targets:#x} cleared; parameter count at {count:#x}')


def verify(binary, manifest):
    section = manifest['ai_weight_cache']
    facts = []
    check_weight(binary, section, facts)
    load_routine(binary, 'country_update', section['country_update'])
    check_update(manifest, section, facts)
    check_scope(binary, section, facts)
    return facts


def fixture(binary, manifest, output):
    """ai_weight_cache.bin: b'SMTAIW01', a routine count, then per routine: rva, size, external count, the bytes, and
    (kind, offset, displacement offset, target) per external. The routines in ROUTINES order."""
    section = manifest['ai_weight_cache']
    data = bytearray(b'SMTAIW01' + struct.pack('<I', len(ROUTINES)))
    for name in ROUTINES:
        rva, code = load_routine(binary, name, section[name])
        records = external_records(binary, code, rva)
        data += struct.pack('<QII', rva, len(code), len(records)) + code
        for kind, offset, disp, target in records:
            data += struct.pack('<IIIQ', kind, offset, disp, target)
    output.mkdir(parents=True, exist_ok=True)
    (output / 'ai_weight_cache.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='ai_weight_cache.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'ai_weight_cache_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print('Wrote ai_weight_cache.bin; game was not launched')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', required=True)
    parser.add_argument('--manifest', type=Path, required=True)
    parser.add_argument('--fixture', type=Path)
    parser.add_argument('--output', type=Path)
    args = parser.parse_args()
    manifest = json.loads(args.manifest.read_text(encoding='utf-8'))
    try:
        binary = Binary(args.exe, expected_sha256=manifest['executable']['sha256'])
    except ValueError as error:
        raise SystemExit(str(error))
    if args.fixture:
        fixture(binary, manifest, args.fixture)
        return
    facts = verify(binary, manifest)
    if args.output:
        report = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                      status='passed', facts=facts)
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'ai_weight_cache: {len(facts)} facts hold on {manifest["build_id"]}; game was not launched')


if __name__ == '__main__':
    main()
