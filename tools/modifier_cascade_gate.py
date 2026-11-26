"""Check the modifier cascade gate of one reviewed build against the executable, and extract the test fixture
(Caspar, feature modifier_cascade_gate; adopted from stellaris-perf by Yidhar, MIT). Static only; never runs the game.

    python tools/modifier_cascade_gate.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json
                                          [--output research/private/<id>/modifier_cascade_gate_verification.json]
    python tools/modifier_cascade_gate.py --exe <stellaris.exe> --manifest <manifest.json> --fixture research/private/<id>
    python tools/modifier_cascade_gate.py --exe <stellaris.exe> --manifest <manifest.json> --candidates

The feature holds a node's full cascade at reviewed call sites, rebuilds the node at once and cascades only when its
content changed (src/modifier_cascade_gate.hpp). This tool checks, from the instructions:

- the rebuild routine locks the node with the system's slim lock at `node_lock`, and addresses the modifier at
  `node_modifier`;
- every site is a `call_length`-byte call of the cascade routine with every category selected, made right after the
  node's dirty byte is set, and the next call on that path is the enqueue routine;
- the merge routine walks a modifier's entries at `entries` / `entry_count` in `entry_size` steps and reads each
  entry's type at `entry_type`, and hands the parent-record array at `parents` / `parent_count` to the append routine;
- the append routine writes a `parent_size` record: multiplier, name and category at their offsets;
- the engine's empty source name answers its hash virtual, at `name_hash_slot`, with zero.

Exit code 0 when every fact holds, 1 with the first that does not. `--candidates` lists every full-mask cascade call
in the executable with the node offset it invalidates, for choosing sites. The fixture modifier_cascade_gate.bin holds
the rebuild routine and every site's routine with their external references; the test runs them.
"""
import argparse
import hashlib
import json
import re
import struct
from pathlib import Path

import capstone
import pefile

from binary_query import Binary
from code_patches import external_records
from extract_test_kernels import externals

ROUTINES = ('cascade', 'rebuild', 'enqueue', 'merge', 'append_parent')
EVERY_CATEGORY = 0xffffffff
# The array object the engine keeps records in: its data pointer and count sit at these offsets inside it.
ARRAY_DATA, ARRAY_COUNT = 8, 0x14
LOCK_IMPORTS = (b'AcquireSRWLockExclusive', b'ReleaseSRWLockExclusive')
RETURN_ZERO = bytes.fromhex('33c0c3')  # xor eax, eax ; ret


def fail(message):
    raise SystemExit(f'modifier_cascade_gate: {message}')


def number(section, key):
    return int(section[key], 16)


def load_routine(binary, name, routine):
    rva, size = int(routine['rva'], 16), routine['size']
    code = binary.read(rva, size)
    if len(code) != size or hashlib.sha256(code).hexdigest() != routine['sha256']:
        fail(f'{name}: bytes differ from the reviewed manifest')
    if 'externals' in routine and externals(binary, code, rva) != [
            (e['kind'], int(e['offset'], 16), int(e['target'], 16)) for e in routine['externals']]:
        fail(f'{name}: external references differ from the manifest')
    return rva, code


def instructions(binary, rva, code):
    return list(binary.cs.disasm(code, rva))


def has(listing, pattern):
    return any(re.fullmatch(pattern, f'{i.mnemonic} {i.op_str}') for i in listing)


def direct_target(ins):
    return ins.operands[0].imm if ins.operands and ins.operands[0].type == capstone.CS_OP_IMM else None


def import_names(binary):
    binary.pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY['IMAGE_DIRECTORY_ENTRY_IMPORT']])
    base = binary.pe.OPTIONAL_HEADER.ImageBase
    return {entry.address - base: entry.name for library in binary.pe.DIRECTORY_ENTRY_IMPORT for entry in library.imports}


def check_rebuild(binary, section, facts):
    rva, code = load_routine(binary, 'rebuild', section['rebuild'])
    listing = instructions(binary, rva, code)
    imports = import_names(binary)
    called = []
    for ins in listing:
        if ins.mnemonic == 'call' and ins.operands[0].type == capstone.CS_OP_MEM and ins.operands[0].mem.base == capstone.x86.X86_REG_RIP:
            called.append(imports.get(ins.address + ins.size + ins.operands[0].mem.disp))
    if tuple(called) != LOCK_IMPORTS:
        fail(f'rebuild: its imported calls must be the slim lock taken then released, found {called}')
    lock = number(section, 'node_lock')
    if not has(listing, rf'lea r\w+, \[rcx \+ {lock:#x}\]'):
        fail(f'rebuild: no lock address taken at node {lock:#x}')
    modifier = number(section, 'node_modifier')
    if not has(listing, rf'lea rcx, \[r\w+ \+ {modifier:#x}\]'):
        fail(f'rebuild: the modifier is not addressed at node {modifier:#x}')
    facts.append(f'rebuild: locks the node at {lock:#x} with the slim lock, addresses the modifier at {modifier:#x}')


def site_facts(listing, index, cascade, enqueue):
    """None when the call at `index` is a held-site shape, else the reason it is not."""
    before = listing[max(0, index - 6):index]
    if not any(i.mnemonic == 'mov' and i.op_str == 'edx, 0xffffffff' for i in before):
        return 'not every category is selected'
    if not any(i.mnemonic == 'xchg' and re.fullmatch(r'byte ptr \[r\w+ \+ 0x[0-9a-f]+\], al', i.op_str) for i in before):
        return 'the dirty byte is not set just before'
    if any(i.mnemonic.startswith('j') or i.mnemonic == 'call' for i in before[-4:]):
        return 'a branch or call sits between the dirty byte and the cascade'
    for ins in listing[index + 1:]:
        if ins.mnemonic == 'call':
            return None if direct_target(ins) == enqueue else 'the next call is not the enqueue routine'
        if ins.mnemonic.startswith('j') or ins.mnemonic == 'ret':
            return 'the path leaves before the node is enqueued'
    return 'the routine ends before the node is enqueued'


def check_sites(binary, section, facts):
    cascade, enqueue = number(section['cascade'], 'rva'), number(section['enqueue'], 'rva')
    length = section['call_length']
    for site in section['sites']:
        at = int(site['site'], 16)
        rva, code = load_routine(binary, f'site {site["site"]}', site['routine'])
        listing = instructions(binary, rva, code)
        index = next((n for n, ins in enumerate(listing) if ins.address == at), None)
        if index is None or listing[index].mnemonic != 'call' or direct_target(listing[index]) != cascade or listing[index].size != length:
            fail(f'site {site["site"]}: not a {length}-byte call of the cascade routine')
        reason = site_facts(listing, index, cascade, enqueue)
        if reason:
            fail(f'site {site["site"]}: {reason}')
        facts.append(f'site {site["site"]}: full cascade right after the dirty byte, enqueue next')


def check_layout(binary, section, facts):
    rva, code = load_routine(binary, 'merge', section['merge'])
    merge = instructions(binary, rva, code)
    entries, count = number(section, 'entries'), number(section, 'entry_count')
    size, kind = number(section, 'entry_size'), number(section, 'entry_type')
    shift = size.bit_length() - 1
    if size != 1 << shift:
        fail('entry_size must be a power of two')
    wanted = (rf'mov r\w+, qword ptr \[r12 \+ {entries:#x}\]', rf'movsxd r\w+, dword ptr \[r12 \+ {count:#x}\]',
              rf'shl r\w+, {shift}', rf'movsxd rax, dword ptr \[r\w+ \+ {kind}\]', rf'add r\w+, {size:#x}')
    for pattern in wanted:
        if not has(merge, pattern):
            fail(f'merge: no instruction matches {pattern}')
    facts.append(f'merge: entries at {entries:#x}, count at {count:#x}, {size}-byte entries, type at {kind:#x}')

    append = number(section['append_parent'], 'rva')
    parents, parent_count = number(section, 'parents'), number(section, 'parent_count')
    calls = [n for n, ins in enumerate(merge) if ins.mnemonic == 'call' and direct_target(ins) == append]
    if not calls:
        fail('merge: never calls the append routine')
    for index in calls:
        before = [f'{i.mnemonic} {i.op_str}' for i in merge[index - 3:index]]
        if f'lea rcx, [rsi + {parents - ARRAY_DATA:#x}]' not in before or f'mov edx, dword ptr [rsi + {parent_count:#x}]' not in before:
            fail(f'merge: the append at {merge[index].address:#x} is not given the parent array and its count')
    if parent_count - (parents - ARRAY_DATA) != ARRAY_COUNT:
        fail('parents and parent_count are not the data and count of one array')

    rva, code = load_routine(binary, 'append_parent', section['append_parent'])
    listing = instructions(binary, rva, code)
    parent_size = number(section, 'parent_size')
    shift = parent_size.bit_length() - 1
    multiplier, name, category = (number(section, key) for key in ('parent_multiplier', 'parent_name', 'parent_category'))
    wanted = (rf'movsxd r\w+, dword ptr \[rcx \+ {ARRAY_COUNT:#x}\]', rf'shl r\w+, {shift}',
              rf'mov qword ptr \[r9 \+ {multiplier}\], r\w+', rf'mov qword ptr \[r9 \+ {name:#x}\], r\w+',
              rf'mov dword ptr \[r9 \+ {category:#x}\], e\w+')
    if parent_size != 1 << shift:
        fail('parent_size must be a power of two')
    for pattern in wanted:
        if not has(listing, pattern):
            fail(f'append_parent: no instruction matches {pattern}')
    facts.append(f'append_parent: {parent_size}-byte records at {parents:#x}, count at {parent_count:#x}; multiplier '
                 f'{multiplier:#x}, name {name:#x}, category {category:#x}')

    # The empty name: the address the append routine leaves in the caller's name slot.
    empty = [ins.address + ins.size + ins.operands[1].mem.disp for ins in listing
             if ins.mnemonic == 'lea' and ins.operands[1].mem.base == capstone.x86.X86_REG_RIP]
    if len(set(empty)) != 1:
        fail('append_parent: expected one static object, the empty name')
    base = binary.pe.OPTIONAL_HEADER.ImageBase
    table = struct.unpack('<Q', binary.read(empty[0], 8))[0] - base
    slot = number(section, 'name_hash_slot')
    if slot % 8:
        fail('name_hash_slot must be a multiple of 8')
    function = struct.unpack('<Q', binary.read(table + slot, 8))[0] - base
    if binary.read(function, len(RETURN_ZERO)) != RETURN_ZERO:
        fail(f'the empty name\'s virtual at table offset {slot:#x} does not return zero')
    facts.append(f'empty name {empty[0]:#x}: its hash virtual at table offset {slot:#x} returns zero')


def verify(binary, section):
    facts = []
    for name in ('cascade', 'enqueue'):
        load_routine(binary, name, section[name])
    check_rebuild(binary, section, facts)
    check_sites(binary, section, facts)
    check_layout(binary, section, facts)
    return facts


def candidates(binary, section):
    """Every full-mask cascade call with the held-site shape: where it is, its routine, the node offset."""
    cascade, enqueue = number(section['cascade'], 'rva'), number(section['enqueue'], 'rva')
    rows = []
    for found in binary.address_refs(cascade):
        if found['kind'] != 'branch_candidate' or not found['function']:
            continue
        at, start = int(found['rva'], 16), int(found['function'][0], 16)
        listing = instructions(binary, start, binary.read(start, at + 0x40 - start))
        index = next((n for n, ins in enumerate(listing) if ins.address == at), None)
        if index is None or listing[index].mnemonic != 'call' or site_facts(listing, index, cascade, enqueue):
            continue
        offsets = [m.group(1) for ins in listing[max(0, index - 8):index]
                   for m in [re.search(r'(?:lea|add) r\w+, (?:\[r\w+ \+ )?(0x[0-9a-f]+)\]?$', f'{ins.mnemonic} {ins.op_str}')] if m]
        rows.append(dict(site=hex(at), routine=found['function'][0], node_offset=offsets[-1] if offsets else None))
    return rows


def fixture(binary, manifest, output):
    """modifier_cascade_gate.bin: b'SMTMCG01', a routine count, then per routine: rva, size, external count, the
    bytes, and (kind, offset, displacement offset, target) per external. The five routines in ROUTINES order, then
    each site's routine in manifest order."""
    section = manifest['modifier_cascade_gate']
    routines = [section[name] for name in ROUTINES] + [site['routine'] for site in section['sites']]
    data = bytearray(b'SMTMCG01' + struct.pack('<I', len(routines)))
    for index, routine in enumerate(routines):
        rva, code = load_routine(binary, f'routine {index}', routine)
        records = external_records(binary, code, rva)
        data += struct.pack('<QII', rva, len(code), len(records)) + code
        for kind, offset, disp, target in records:
            data += struct.pack('<IIIQ', kind, offset, disp, target)
    output.mkdir(parents=True, exist_ok=True)
    (output / 'modifier_cascade_gate.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='modifier_cascade_gate.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'modifier_cascade_gate_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print('Wrote modifier_cascade_gate.bin; game was not launched')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', required=True)
    parser.add_argument('--manifest', type=Path, required=True)
    parser.add_argument('--fixture', type=Path)
    parser.add_argument('--candidates', action='store_true')
    parser.add_argument('--output', type=Path)
    args = parser.parse_args()
    manifest = json.loads(args.manifest.read_text(encoding='utf-8'))
    try:
        binary = Binary(args.exe, expected_sha256=manifest['executable']['sha256'])
    except ValueError as error:
        raise SystemExit(str(error))
    section = manifest['modifier_cascade_gate']
    if args.fixture:
        fixture(binary, manifest, args.fixture)
        return
    if args.candidates:
        print(json.dumps(candidates(binary, section), indent=2))
        return
    facts = verify(binary, section)
    if args.output:
        report = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                      status='passed', facts=facts)
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'modifier_cascade_gate: {len(facts)} facts hold on {manifest["build_id"]}; game was not launched')


if __name__ == '__main__':
    main()
