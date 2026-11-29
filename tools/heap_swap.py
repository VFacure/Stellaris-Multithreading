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

The engine's shared scripted trigger instances (C-108) are served under one lock with this feature, because mimalloc
reuses a freed block at once and so turns the engine's load-time race on them into a crash. The rules, checked here:

- The instance builder is the one routine that formats "Scripted Trigger %s is invalid at %s".
- Among its direct callees, exactly two share globals in a writable section: the cache's lookup (it also calls itself
  when the table grows) and its release (also called from the call site's destructors).
- Every other routine that touches those globals has no direct caller: the static constructor and destructor, which run
  before and after the game.
- The builder publishes a new instance in the cache entry (`+0x20`) before the call that reads the template into it
  (`call [rax+0x28]`), and counts a shared use with a plain `inc qword [reg+0x28]`, not an atomic.
- None of the three calls a lock or wait import, so the engine serializes nothing around them itself.

The fixture heap_swap.bin holds the five routines with their external references, from the reviewed manifest only.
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
from code_patches import external_records, rip_users, routine_of, string_rva, text_section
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


LOCK_IMPORTS = ('AcquireSRWLockExclusive', 'AcquireSRWLockShared', 'EnterCriticalSection', 'TryEnterCriticalSection',
                'WaitForSingleObject', 'WaitForMultipleObjects', 'SleepConditionVariableSRW', 'SleepConditionVariableCS')
INVALID_TRIGGER = 'Scripted Trigger %s is invalid at %s'


def import_slots(binary, names):
    binary.pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY['IMAGE_DIRECTORY_ENTRY_IMPORT']])
    base = binary.pe.OPTIONAL_HEADER.ImageBase
    return {item.address - base: item.name.decode() for entry in binary.pe.DIRECTORY_ENTRY_IMPORT
            for item in entry.imports if item.name and item.name.decode() in names}


def writable_rva(binary, rva):
    return any(s.Characteristics & 0x80000000 and s.VirtualAddress <= rva < s.VirtualAddress + s.Misc_VirtualSize
               for s in binary.pe.sections)


def instance_cache(binary, text_rva, text):
    """The engine's shared scripted trigger instances: the builder, the cache's lookup and release, and the evidence
    that the builder publishes before it fills and that nothing serializes them (C-108)."""
    message = string_rva(binary, INVALID_TRIGGER)
    builders = {routine_of(binary, r) for r, _, _ in rip_users(binary, text_rva, text, message)}
    if len(builders) != 1:
        raise SystemExit(f'instance cache: {len(builders)} routines format {INVALID_TRIGGER!r}')
    build, build_size = builders.pop()
    instructions = list(binary.cs.disasm(binary.read(build, build_size), build))
    callees = sorted({int(i.op_str, 16) for i in instructions if i.mnemonic == 'call' and i.op_str.startswith('0x')})
    data_of = {}
    for callee in callees:
        if not any(start == callee for start, _ in binary.functions):
            continue  # a leaf routine without an unwind entry: not the cache's lookup or release, which keep frames
        size = kernel_size(binary, callee)
        data_of[callee] = {t for i in binary.cs.disasm(binary.read(callee, size), callee)
                           for t in [rip_target(i)] if t is not None and writable_rva(binary, t)}
    callees = sorted(data_of)
    def direct_callers(target):
        return {routine_of(binary, int(r['rva'], 16))[0] for r in binary.address_refs(target) if r['kind'] != 'rip_candidate'}

    def outside_users(pair, shared):
        """Routines other than the pair that touch the shared globals."""
        return {routine_of(binary, rva)[0] for target in shared for rva, _, _ in rip_users(binary, text_rva, text, target)} - set(pair)
    # The cache's pair: the two callees sharing globals that no other routine with a caller touches. (The C runtime's
    # memset and memcpy share a CPU-feature global too, which many routines read.)
    pairs = []
    for a in callees:
        for b in callees:
            shared = sorted(data_of[a] & data_of[b]) if a < b else []
            if shared:
                others = outside_users((a, b), shared)
                if not any(direct_callers(r) for r in others):
                    pairs.append((a, b, shared, others))
    if len(pairs) != 1:
        raise SystemExit(f'instance cache: {len(pairs)} pairs of the builder\'s callees own their shared globals (expected 1)')
    first, second, shared, others = pairs[0]
    # A call from inside the callee's own run of unwind entries (a chained part, such as the lookup's growth) is itself.
    callers = {c: {c if c <= r < c + kernel_size(binary, c) else r for r in direct_callers(c)} for c in (first, second)}
    # The lookup is called by the builder and by itself (the table's growth); the release by the builder and others.
    lookup = next((c for c in (first, second) if callers[c] <= {build, c}), None)
    release = second if lookup == first else first
    if lookup is None or not callers[release] - {build, release}:
        raise SystemExit(f'instance cache: cannot tell the lookup from the release ({callers})')
    others = {r for r in others if not any(c <= r < c + kernel_size(binary, c) for c in (first, second))}
    publish = [i.address for i in instructions if i.mnemonic == 'mov' and re.fullmatch(r'qword ptr \[r\w+ \+ 0x20\], rax', i.op_str)]
    fill = [i.address for i in instructions if i.mnemonic == 'call' and i.op_str == 'qword ptr [rax + 0x28]']
    count = [i.address for i in instructions if i.mnemonic == 'inc' and re.fullmatch(r'qword ptr \[r\w+ \+ 0x28\]', i.op_str)]
    if len(publish) != 1 or len(fill) != 1 or len(count) != 1 or not publish[0] < fill[0]:
        raise SystemExit(f'instance cache: publish {publish}, fill {fill}, shared count {count}: not the reviewed shape')
    locks = import_slots(binary, LOCK_IMPORTS)
    for name, rva in (('builder', build), ('lookup', lookup), ('release', release)):
        size = kernel_size(binary, rva)
        used = sorted({locks[t] for i in binary.cs.disasm(binary.read(rva, size), rva)
                       for t in [rip_target(i)] if i.mnemonic in ('call', 'jmp') and t in locks})
        if used:
            raise SystemExit(f'instance cache: the {name} calls {used}')
    return dict(instance_build=describe(binary, build), instance_release=describe(binary, release),
                evidence=dict(message=hex(message), lookup=hex(lookup), globals=[hex(g) for g in shared],
                              release_callers=sorted(hex(c) for c in callers[release]),
                              static_users=sorted(hex(r) for r in others), publish=hex(publish[0]), fill=hex(fill[0]),
                              shared_count=hex(count[0]), lock_imports_called='none'))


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
    instances = instance_cache(binary, text_rva, text)
    report = dict(executable_sha256=binary.sha256, game_launched=False, status='discovery report, not a manifest',
                  mimalloc_heap=dict(**{n: describe(binary, named[n]) for n in NAMES}, crt_heap=hex(handle),
                                     instance_build=instances['instance_build'],
                                     instance_release=instances['instance_release'],
                                     evidence=dict(heap_initialization=hex(init),
                                                   imports={hex(k): v for k, v in sorted(slots.items())},
                                                   only_loads_of_crt_heap=[hex(named[n]) for n in NAMES],
                                                   instance_cache=instances['evidence'])))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print('CRT heap ' + hex(handle) + ': ' + ', '.join(f'{n} {named[n]:#x}' for n in NAMES) + f'; wrote {args.output}')


if __name__ == '__main__':
    main()
