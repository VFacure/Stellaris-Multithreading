"""Check the allocation cache's routines of one reviewed build against the executable, and extract the test fixture
(Caspar, feature alloc_cache; adopted from stellaris-perf by Yidhar, MIT). Static only; never runs the game.

    python tools/alloc_cache.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json
                                [--output research/private/<id>/alloc_cache_verification.json]
    python tools/alloc_cache.py --exe <stellaris.exe> --manifest <manifest.json> --fixture research/private/<id>

The feature hooks the engine's operator new and free, and asks the allocator's size routine how big a freed block is
(src/alloc_cache.hpp). This tool checks, from the instructions:

- operator new allocates through the base allocation routine, directly or through one jump;
- operator delete, the jump that follows operator new, reaches free, so a deleted block passes the free hook;
- free does nothing but jump to the base release routine;
- the base allocation, the base release and the size routine each call the matching system heap function with the
  same heap handle global, so a block of operator new can be sized and released by the other two;
- operator new and free each begin with at least five bytes of instructions that can be moved, so a hook fits.

Exit code 0 when every fact holds, 1 with the first that does not. The fixture alloc_cache.bin holds the five routines
with their external references; the test runs them.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

import capstone
import pefile

from binary_query import Binary
from code_patches import external_records
from extract_test_kernels import externals

ROUTINES = ('operator_new', 'free', 'malloc_base', 'free_base', 'size_base')
HEAP_FUNCTION = dict(malloc_base=b'HeapAlloc', free_base=b'HeapFree', size_base=b'HeapSize')
HOOK_BYTES = 5
JUMP_LIMIT = 3


def fail(message):
    raise SystemExit(f'alloc_cache: {message}')


def load(binary, section):
    found = {}
    for name in ROUTINES:
        routine = section[name]
        rva, size = int(routine['rva'], 16), routine['size']
        code = binary.read(rva, size)
        if len(code) != size or hashlib.sha256(code).hexdigest() != routine['sha256']:
            fail(f'{name}: bytes differ from the reviewed manifest')
        if externals(binary, code, rva) != [(e['kind'], int(e['offset'], 16), int(e['target'], 16)) for e in routine['externals']]:
            fail(f'{name}: external references differ from the manifest')
        found[name] = (rva, list(binary.cs.disasm(code, rva)))
    return found


def follow_jumps(binary, address):
    """Where a chain of at most JUMP_LIMIT plain jumps starting at `address` ends."""
    for _ in range(JUMP_LIMIT):
        ins = next(binary.cs.disasm(binary.read(address, 16), address))
        if ins.mnemonic != 'jmp' or ins.operands[0].type != capstone.CS_OP_IMM:
            break
        address = ins.operands[0].imm
    return address


def import_names(binary):
    binary.pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY['IMAGE_DIRECTORY_ENTRY_IMPORT']])
    base = binary.pe.OPTIONAL_HEADER.ImageBase
    return {entry.address - base: entry.name for library in binary.pe.DIRECTORY_ENTRY_IMPORT for entry in library.imports}


def rip_target(ins, operand):
    return ins.address + ins.size + operand.mem.disp


def heap_use(name, listing, imports):
    """The heap handle global the routine passes in rcx to its system heap call."""
    wanted = HEAP_FUNCTION[name]
    handle = None
    for index, ins in enumerate(listing):
        indirect = ins.mnemonic in ('call', 'jmp') and ins.operands[0].type == capstone.CS_OP_MEM and \
            ins.operands[0].mem.base == capstone.x86.X86_REG_RIP
        if not indirect or imports.get(rip_target(ins, ins.operands[0])) != wanted:
            continue
        for earlier in reversed(listing[max(0, index - 4):index]):
            if earlier.mnemonic == 'mov' and earlier.op_str.startswith('rcx, qword ptr [rip'):
                handle = rip_target(earlier, earlier.operands[1])
                break
        if handle is None:
            fail(f'{name}: {wanted.decode()} is not given a heap handle read from a global')
    if handle is None:
        fail(f'{name}: never calls {wanted.decode()}')
    return handle


def movable_prefix(name, listing):
    covered = 0
    for ins in listing:
        if covered >= HOOK_BYTES:
            return covered
        relative = any(op.type == capstone.CS_OP_MEM and op.mem.base == capstone.x86.X86_REG_RIP for op in ins.operands)
        if ins.mnemonic.startswith('j') or ins.mnemonic in ('call', 'ret') or relative:
            fail(f'{name}: only {covered} movable bytes at its entry, a hook needs {HOOK_BYTES}')
        covered += ins.size
    fail(f'{name}: shorter than a hook')


def verify(binary, section):
    routines = load(binary, section)
    rva = {name: routines[name][0] for name in ROUTINES}
    facts = []

    new_listing = routines['operator_new'][1]
    reached = {follow_jumps(binary, ins.operands[0].imm) for ins in new_listing
               if ins.mnemonic == 'call' and ins.operands[0].type == capstone.CS_OP_IMM}
    if rva['malloc_base'] not in reached:
        fail('operator_new: no call reaches the base allocation routine')
    facts.append('operator new allocates through the base allocation routine')

    after_new = rva['operator_new'] + section['operator_new']['size']
    if follow_jumps(binary, after_new) != rva['free'] or next(binary.cs.disasm(binary.read(after_new, 16), after_new)).mnemonic != 'jmp':
        fail('the jump that follows operator new (operator delete) does not reach free')
    facts.append('operator delete reaches free')

    free_listing = routines['free'][1]
    if free_listing[-1].mnemonic != 'jmp' or free_listing[-1].operands[0].imm != rva['free_base'] or \
            any(i.mnemonic in ('call', 'ret') or (i.mnemonic.startswith('j') and i is not free_listing[-1]) for i in free_listing):
        fail('free: must do nothing but jump to the base release routine')
    facts.append('free jumps to the base release routine')

    imports = import_names(binary)
    handles = {name: heap_use(name, routines[name][1], imports) for name in HEAP_FUNCTION}
    if len(set(handles.values())) != 1:
        fail(f'the three base routines use different heap handles: {handles}')
    facts.append(f'HeapAlloc, HeapFree and HeapSize are called with the heap handle at {next(iter(handles.values())):#x}')

    for name in ('operator_new', 'free'):
        facts.append(f'{name}: {movable_prefix(name, routines[name][1])} movable bytes at its entry')
    return facts


def fixture(binary, manifest, output):
    """alloc_cache.bin: b'SMTALC01', then per routine in ROUTINES order: rva, size, external count, the bytes, and
    (kind, offset, displacement offset, target) per external."""
    section = manifest['alloc_cache']
    load(binary, section)
    data = bytearray(b'SMTALC01')
    for name in ROUTINES:
        rva, size = int(section[name]['rva'], 16), section[name]['size']
        code = binary.read(rva, size)
        records = external_records(binary, code, rva)
        data += struct.pack('<QII', rva, len(code), len(records)) + code
        for kind, offset, disp, target in records:
            data += struct.pack('<IIIQ', kind, offset, disp, target)
    output.mkdir(parents=True, exist_ok=True)
    (output / 'alloc_cache.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='alloc_cache.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'alloc_cache_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print('Wrote alloc_cache.bin; game was not launched')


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
    facts = verify(binary, manifest['alloc_cache'])
    if args.output:
        report = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                      status='passed', facts=facts)
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'alloc_cache: {len(facts)} facts hold on {manifest["build_id"]}; game was not launched')


if __name__ == '__main__':
    main()
