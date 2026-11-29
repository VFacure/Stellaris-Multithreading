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

The engine's deferred modifier links (B-41) are kept exact with this feature, because mimalloc hands a destroyed
object's memory out again at once and so turns the engine's stale link store into a crash. The rules, checked here:

- The link pass is the one routine that formats "Invalid modifier %s at %s". In it, one store writes a found modifier's
  index (`cmp edx, 0x7fffffff`, `je`, `mov rax, [node]`, `mov dword [rax + field], edx`): the field, and the link's
  target at +0 of its node.
- The pass loads the link registry from one global just before its loop (`test`, `je`, then the registry's data
  pointer and its 32-bit count), and after the loop hands the registry to the clear, which sets that count to 0.
- Exactly one other routine touches the global: the one that creates the registry and appends a link, at the index
  the count holds (an append), after it stored the unresolved index 0x7fffffff in the field.
- The script value is the class whose constructors store its vtable at +0 and 0x7fffffff in the field. The vtable's
  first slot is its deleting destructor, whose first call is the destructor, the routine hooked; it stores the same
  vtable at +0.
- The global's load before the loop is the mid-routine run: one whole instruction that no branch of the pass enters.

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


INVALID_MODIFIER = 'Invalid modifier %s at %s'
UNRESOLVED_INDEX = 0x7fffffff
REGISTER_NUMBER = dict(rax=0, rcx=1, rdx=2, rbx=3, rbp=5, rsi=6, rdi=7, r8=8, r9=9, r10=10, r11=11, r12=12, r13=13,
                       r14=14, r15=15)


def rip_operand_users(binary, text_rva, text, target):
    """{routine: [instruction]} for every instruction whose RIP-relative memory operand is target, immediates included
    (rip_users misses a form such as `cmp qword ptr [rip + g], 0`)."""
    import numpy as np
    raw = np.frombuffer(text, dtype=np.uint8)
    n = len(raw) - 4
    disp = (raw[:n].astype(np.int64) | raw[1:n + 1].astype(np.int64) << 8 | raw[2:n + 2].astype(np.int64) << 16 |
            raw[3:n + 3].astype(np.int64) << 24)
    disp = np.where(disp >= 2**31, disp - 2**32, disp)
    found = {}
    for extra in (0, 1, 2, 4):
        for i in np.nonzero(text_rva + np.arange(n) + 4 + extra + disp == target)[0]:
            at = text_rva + int(i)
            for back in range(7, 0, -1):  # the longest decode first: a REX prefix belongs to the instruction
                ins = next(binary.cs.disasm(binary.read(at - back, 16), at - back), None)
                if ins and ins.address + ins.size > at + 3 and rip_target(ins) == target:
                    span = binary.enclosing(ins.address)
                    if span:
                        routine = routine_of(binary, span[0])[0]
                        if ins.address not in [x.address for x in found.get(routine, [])]:
                            found.setdefault(routine, []).append(ins)
                    break
    return found


def modifier_links(binary, text_rva, text):
    """The engine's deferred modifier links: the pass, its registry, the run before its loop, the registration and the
    script value's destructor (B-41)."""
    message = string_rva(binary, INVALID_MODIFIER)

    def link_stores(code):
        found = []
        for k in range(len(code) - 3):
            compare, skip, load, store = code[k:k + 4]
            field = re.fullmatch(r'dword ptr \[rax \+ (0x[0-9a-f]+)\], edx', store.op_str)
            node = re.fullmatch(r'rax, qword ptr \[(r\w+)\]', load.op_str)
            if (compare.mnemonic == 'cmp' and compare.op_str == f'edx, {UNRESOLVED_INDEX:#x}' and skip.mnemonic == 'je'
                    and load.mnemonic == 'mov' and node and store.mnemonic == 'mov' and field):
                found.append((store.address, int(field.group(1), 16)))
        return found
    # Two routines format the message; the pass is the one that stores a found index through a link.
    passes = []
    for start, size in {routine_of(binary, r) for r, _, _ in rip_users(binary, text_rva, text, message)}:
        code = list(binary.cs.disasm(binary.read(start, size), start))
        stores = link_stores(code)
        if stores:
            passes.append((start, code, stores))
    if len(passes) != 1 or len(passes[0][2]) != 1:
        raise SystemExit(f'modifier links: {len(passes)} routines format {INVALID_MODIFIER!r} and store through a link')
    link_pass, code, ((link_store, field),) = passes[0]
    loads = []
    for k in range(len(code) - 4):
        load, test, skip, data, count = code[k:k + 5]
        target = rip_target(load)
        reg = load.op_str.split(',')[0]
        data_at = re.fullmatch(rf'\w+, qword ptr \[{reg} \+ (0x[0-9a-f]+|\d+)\]', data.op_str)
        count_at = re.fullmatch(rf'\w+, dword ptr \[{reg} \+ (0x[0-9a-f]+|\d+)\]', count.op_str)
        if (load.mnemonic == 'mov' and target is not None and reg in REGISTER_NUMBER and test.op_str == f'{reg}, {reg}' and
                skip.mnemonic == 'je' and data.mnemonic == 'mov' and data_at and count.mnemonic == 'movsxd' and count_at
                and writable_rva(binary, target) and load.address < link_store):
            loads.append((load, target, reg, int(data_at.group(1), 0), int(count_at.group(1), 0)))
    if len(loads) != 1:
        raise SystemExit(f'modifier links: {len(loads)} registry loads before the pass\'s loop')
    run, registry, reg, data_offset, count_offset = loads[0]
    # No branch of the pass lands inside the run: it is replaced whole.
    for ins in code:
        if ins.group(capstone.CS_GRP_JUMP) or ins.group(capstone.CS_GRP_CALL):
            operand = ins.operands[0] if ins.operands else None
            if operand is not None and operand.type == capstone.CS_OP_IMM and run.address < operand.imm < run.address + run.size:
                raise SystemExit(f'modifier links: {ins.address:#x} branches into the run at {run.address:#x}')
    # The clear: the pass hands it the registry after the loop, and it zeroes the count.
    clears = [int(code[k + 1].op_str, 16) for k in range(len(code) - 1)
              if code[k].mnemonic == 'mov' and code[k].op_str == f'rcx, {reg}' and code[k + 1].mnemonic == 'call'
              and code[k + 1].op_str.startswith('0x') and code[k].address > link_store - 0x400]
    clears = [c for c in clears if any(re.fullmatch(rf'dword ptr \[r\w+ \+ {count_offset:#x}\], e\w+', i.op_str) and
                                       i.mnemonic == 'mov' for i in binary.cs.disasm(binary.read(c, kernel_size(binary, c)), c))]
    if len(clears) != 1:
        raise SystemExit(f'modifier links: {len(clears)} clears of the registry after the pass\'s loop')
    users = rip_operand_users(binary, text_rva, text, registry)
    others = set(users) - {link_pass}
    if len(others) != 1:
        raise SystemExit(f'modifier links: the registry {registry:#x} has {len(others)} users besides the pass')
    registration = others.pop()
    if not any(i.mnemonic == 'mov' and i.op_str.startswith('qword ptr [rip') for i in users[registration]):
        raise SystemExit(f'modifier links: {registration:#x} does not create the registry')
    reg_code = list(binary.cs.disasm(binary.read(registration, kernel_size(binary, registration)), registration))
    appends = [k for k in range(len(reg_code) - 3) if rip_target(reg_code[k]) == registry and
               reg_code[k].op_str.startswith('rcx, ') and
               any(i.op_str == f'edx, dword ptr [rcx + {count_offset:#x}]' for i in reg_code[k + 1:k + 3])]
    unresolved = [i for i in reg_code if i.mnemonic == 'cmp' and i.op_str == f'eax, {UNRESOLVED_INDEX:#x}']
    marks = [i for i in reg_code if i.mnemonic == 'mov' and re.fullmatch(rf'dword ptr \[r\w+ \+ {field:#x}\], eax', i.op_str)]
    if len(appends) != 1 or not unresolved or not marks:
        raise SystemExit(f'modifier links: {registration:#x} is not the reviewed append of an unresolved link')
    # The script value: the vtable its constructors store with the unresolved index in the field.
    pattern = re.compile(rb'\x41?\xc7[\x80-\x83\x85-\x87]' + re.escape(struct.pack('<iI', field, UNRESOLVED_INDEX)), re.S)
    builders = {routine_of(binary, text_rva + m.start())[0] for m in pattern.finditer(text)
                if binary.enclosing(text_rva + m.start())}
    vtables = set()
    for builder in builders:
        head = list(binary.cs.disasm(binary.read(builder, 0x40), builder))
        for k in range(len(head) - 1):
            if head[k].mnemonic == 'lea' and head[k].op_str.startswith('rax, [rip') and \
                    head[k + 1].op_str == 'qword ptr [rcx], rax':
                vtables.add(rip_target(head[k]))
    if len(vtables) != 1:
        raise SystemExit(f'modifier links: the value constructors {sorted(map(hex, builders))} store {len(vtables)} vtables')
    vtable = vtables.pop()
    image = binary.pe.OPTIONAL_HEADER.ImageBase
    deleting = struct.unpack('<Q', binary.read(vtable, 8))[0] - image
    first_call = next(i for i in binary.cs.disasm(binary.read(deleting, kernel_size(binary, deleting)), deleting)
                      if i.mnemonic == 'call')
    release = int(first_call.op_str, 16)
    head = list(binary.cs.disasm(binary.read(release, 0x20), release))
    if not any(i.mnemonic == 'lea' and rip_target(i) == vtable for i in head):
        raise SystemExit(f'modifier links: {release:#x}, the deleting destructor\'s first call, does not store the vtable')
    return dict(value_release=describe(binary, release),
                link_pass=dict(routine=describe(binary, link_pass), site=hex(run.address), length=run.size,
                               original=bytes(run.bytes).hex()),
                link_registry=hex(registry), link_register=REGISTER_NUMBER[reg], link_data_offset=hex(data_offset),
                link_count_offset=hex(count_offset), link_target_offset='0x0',
                evidence=dict(message=hex(message), link_store=hex(link_store), field=hex(field), clear=hex(clears[0]),
                              registration=hex(registration), value_vtable=hex(vtable), deleting_destructor=hex(deleting),
                              value_constructors=sorted(hex(b) for b in builders)))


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
    links = modifier_links(binary, text_rva, text)
    link_evidence = links.pop('evidence')
    report = dict(executable_sha256=binary.sha256, game_launched=False, status='discovery report, not a manifest',
                  mimalloc_heap=dict(**{n: describe(binary, named[n]) for n in NAMES}, crt_heap=hex(handle),
                                     instance_build=instances['instance_build'],
                                     instance_release=instances['instance_release'], **links,
                                     evidence=dict(heap_initialization=hex(init),
                                                   imports={hex(k): v for k, v in sorted(slots.items())},
                                                   only_loads_of_crt_heap=[hex(named[n]) for n in NAMES],
                                                   instance_cache=instances['evidence'],
                                                   modifier_links=link_evidence)))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print('CRT heap ' + hex(handle) + ': ' + ', '.join(f'{n} {named[n]:#x}' for n in NAMES) + f'; wrote {args.output}')


if __name__ == '__main__':
    main()
