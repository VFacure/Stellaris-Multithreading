"""Discovery report and test fixture for feature mimalloc_heap (bit 2^48). Static only; the game is never launched.

    python tools/heap_swap.py --exe <stellaris.exe> --expected-sha256 <hash> --output <report.json>
    python tools/heap_swap.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json --output research/private/<id>

The idea is adopted from stellaris-engine-fixes by Anodarai (MIT, `mimalloc`): the executable's static C runtime heap
(`_malloc_base`, `_calloc_base`, `_realloc_base`, `_free_base`, `_msize_base`) is served by mimalloc. The rules below are
this project's own, checked on the executable:

- The CRT heap handle is the one global that exactly one routine stores (heap initialization) and that the five heap
  routines load into rcx right before calling a Win32 heap import through the import table.
- `_malloc_base` and `_calloc_base` call HeapAlloc; calloc's call passes HEAP_ZERO_MEMORY (`mov edx, 8`), malloc's
  passes 0. `_realloc_base` calls HeapReAlloc and calls `_malloc_base` and `_free_base` directly. `_free_base` calls
  HeapFree, `_msize_base` jumps to HeapSize.
- No other routine in .text loads the handle, so no other code reaches the CRT heap behind the hooks' back.

The fixture heap_swap.bin holds the five routines with their external references, from the reviewed manifest only.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

import capstone
import pefile

from binary_query import Binary
from code_patches import external_records, text_section
from extract_test_kernels import externals
from fleet_kernels import kernel_size

FEATURE_BIT = 2**48
NAMES = ('malloc_base', 'calloc_base', 'realloc_base', 'free_base', 'msize_base')
IMPORT_OF = dict(malloc_base='HeapAlloc', calloc_base='HeapAlloc', realloc_base='HeapReAlloc', free_base='HeapFree',
                 msize_base='HeapSize')


def describe(binary, rva):
    size = kernel_size(binary, rva)
    code = binary.read(rva, size)
    return dict(rva=hex(rva), size=size, sha256=hashlib.sha256(code).hexdigest(),
                externals=[dict(kind=k, offset=hex(o), target=hex(t)) for k, o, t in externals(binary, code, rva)])


def heap_imports(binary):
    binary.pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY['IMAGE_DIRECTORY_ENTRY_IMPORT']])
    slots = {}
    for entry in binary.pe.DIRECTORY_ENTRY_IMPORT:
        for item in entry.imports:
            if item.name and item.name.decode() in set(IMPORT_OF.values()):
                slots[item.address - binary.pe.OPTIONAL_HEADER.ImageBase] = item.name.decode()
    if len(set(slots.values())) != 4:
        raise SystemExit(f'heap imports: found {sorted(set(slots.values()))}')
    return slots


def rip_target(ins):
    memory = [o for o in ins.operands if o.type == capstone.CS_OP_MEM and o.mem.base == capstone.x86.X86_REG_RIP]
    return ins.address + ins.size + memory[0].mem.disp if memory else None


def heap_global_users(binary, text_rva, text):
    """{global: {routine: [(kind, instruction)]}} for every rip-relative qword load or store in .text."""
    users = {}
    for i in range(len(text) - 7):
        if text[i] in (0x48, 0x4c) and text[i + 1] in (0x8b, 0x89) and (text[i + 2] & 0xc7) == 0x05:
            target = text_rva + i + 7 + struct.unpack_from('<i', text, i + 3)[0]
            span = binary.enclosing(text_rva + i)
            if span:
                users.setdefault(target, {}).setdefault(span[0], []).append('load' if text[i + 1] == 0x8b else 'store')
    return users


def classify(binary, rva, slots, handle):
    """Which heap routine this is, from the import it calls right after loading the handle into rcx."""
    size = kernel_size(binary, rva)
    instructions = list(binary.cs.disasm(binary.read(rva, size), rva))
    for k, ins in enumerate(instructions):
        if ins.mnemonic == 'mov' and ins.op_str.startswith('rcx, qword ptr [rip') and rip_target(ins) == handle:
            for later in instructions[k + 1:k + 6]:
                if later.mnemonic in ('call', 'jmp') and rip_target(later) in slots:
                    name = slots[rip_target(later)]
                    window = instructions[max(0, k - 6):k + 6]
                    zero = any(i.mnemonic == 'mov' and i.op_str == 'edx, 8' for i in window)
                    if name == 'HeapAlloc':
                        return 'calloc_base' if zero else 'malloc_base'
                    return {v: n for n, v in IMPORT_OF.items() if n not in ('malloc_base', 'calloc_base')}[name]
    return None


def fixture(binary, manifest_path, output):
    """heap_swap.bin: b'SMTHSW01'; per routine in NAMES order: size, external count, the bytes, then (kind, offset,
    displacement offset, target) per external."""
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    data = bytearray(b'SMTHSW01')
    for name in NAMES:
        routine = manifest['mimalloc_heap'][name]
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
    (output / 'heap_swap.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='heap_swap.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'heap_swap_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print('Wrote heap_swap.bin; game was not launched')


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
    slots = heap_imports(binary)
    text_rva, text = text_section(binary)
    found = {}
    for handle, routines in heap_global_users(binary, text_rva, text).items():
        stores = [r for r, kinds in routines.items() if 'store' in kinds]
        loads = [r for r, kinds in routines.items() if 'load' in kinds and 'store' not in kinds]
        if len(stores) != 1 or len(loads) != 5:
            continue
        named = {}
        for routine in loads:
            name = classify(binary, routine, slots, handle)
            if name:
                named[name] = routine
        if sorted(named) == sorted(NAMES):
            found[handle] = (named, stores[0])
    if len(found) != 1:
        raise SystemExit(f'CRT heap: {len(found)} globals have one store and the five heap routines as their only loads')
    handle, (named, init) = found.popitem()
    realloc_calls = {e['target'] for e in describe(binary, named['realloc_base'])['externals'] if e['kind'] == 'call'}
    if not {hex(named['malloc_base']), hex(named['free_base'])} <= realloc_calls:
        raise SystemExit('_realloc_base does not call _malloc_base and _free_base directly')
    report = dict(executable_sha256=binary.sha256, game_launched=False, status='discovery report, not a manifest',
                  mimalloc_heap=dict(**{n: describe(binary, named[n]) for n in NAMES}, crt_heap=hex(handle),
                                     evidence=dict(heap_initialization=hex(init),
                                                   imports={hex(k): v for k, v in sorted(slots.items())},
                                                   only_loads_of_crt_heap=[hex(named[n]) for n in NAMES])))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print('CRT heap ' + hex(handle) + ': ' + ', '.join(f'{n} {named[n]:#x}' for n in NAMES) + f'; wrote {args.output}')


if __name__ == '__main__':
    main()
