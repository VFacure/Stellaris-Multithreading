"""Discovery for path_keep_days (second word, bit 22; an earlier change, the second agent): what the galaxy search reads, who writes it, and
which of its callees read live state. Static only; the game is never launched. tools/path_cache.py calls keep_discover()
and checks the result against the reviewed manifest's path_cache section.

Rules, checked on the executable (research/Fleet Performance.md):

- The search parameters: the search's one callee it calls twice (once from the fleet, once from the context's fleet).
  The fleet's validity test before it: `mov rcx, [rbx]; add rcx, OBJECT; mov rax, [rcx]; call [rax + SLOT]`. The
  parameters' size: the end of the builder's furthest store through its out pointer.
- The search core: the search's other callee. Its three A* variants are its callees of more than 2,000 bytes.
- A table reader: a routine of at most 0x1c0 bytes that tests an index against `[reg + COUNT]` and loads its table
  from `[reg + COUNT - 0xc]` (an engine vector: data at +8, count at +0x14 of the vector object), then reads a byte or
  a word of it; out of range it calls (or jumps to) a fallback.
- The tree: every routine the core reaches by direct call, entering no allocator (the static runtime and the heap
  helpers at the end of .text), no table reader (so no reader's fallback), no live scan and not the gateway check.
- Lanes table: the reader every expansion calls (byte). Systems table: the reader the cost routine calls (word; the
  cost routine is the variants' common callee that reads the system's storm field). Relations table: the reader the
  mixed check calls (byte), the mixed check being the systems reader's fallback. Intel table: the mixed check's other
  byte reader. Remembered systems: the mixed check's callee that walks `[rcx + DATA]` by `[rcx + COUNT] * 5 * 8`.
- The flags: the intel reader's `mov rax, [rbx + OBJECT]; mov ecx, [rax + FLAGS]; shr rcx, N`; its first test returns
  full intel, its second (the override) leaves the table. The intel debug byte: the byte test that opens the intel reader.
  The rule global: the lanes-or-systems reader's `cmp dword ptr [rip + G], 1` (the systems reader with a bit-2 test).
- The storm field and table: the cost routine's `mov rdx, [rip + TABLE]` and `mov r8d, [rdi + FIELD]`.
- The rebuilders: for each of the three tables, the one routine in the executable that takes `lea R, [rcx + VECTOR]`
  (VECTOR = data - 8) and resets `[R + 0x14]` (the count) right after.
- The storm writers: every routine that stores a dword to `[reg + FIELD]`. The system constructor stores it among a run
  of at least twenty field stores of one object (left out: a new system is reached only after the table builder runs).
  The two with no direct caller, each named once in .rdata, are the storm's add (stores a register) and remove (stores
  -1) virtuals. The one with a direct caller is the game-load fixup.
- Live routines: every reader's fallback that is not itself in the tree; every direct callee of the tree's routines
  that walks a system's fleet list (`[reg + 0x1268]` and `[reg + 0x1274]`); and the expansions' gateway check (the
  callee that reads the owner's `+0x1fa8`). A tree routine whose callees are all scans and which is the tree's only
  caller of some of them is marked in their place (0xcb1080 calls 0xcb11b0 first, so it dominates its three scans; one
  of them is the threat cache's detour).
"""
import hashlib
import struct

from logistics_cache import callers, direct_calls
from ship_daily import body, disp, rip, routine_record, routine_size, text

LIVE_FLEET_LIST = ('+ 0x1268]', '+ 0x1274]')
GATEWAY_FIELD = '+ 0x1fa8]'
ALLOCATOR_FROM = 0x1c00000   # the static runtime and the engine's heap helpers sit at the end of .text on 4.6.0


def leaf_size(binary, rva):
    """A routine without unwind data (a leaf): its bytes up to the padding after the last return no branch passes."""
    end = rva
    furthest = rva
    for ins in binary.cs.disasm(binary.read(rva, 0x1000), rva):
        if ins.mnemonic == 'int3' and ins.address > furthest:
            return ins.address - rva
        end = ins.address + ins.size
        if ins.mnemonic.startswith('j') and ins.op_str.startswith('0x'):
            furthest = max(furthest, int(ins.op_str, 16))
    raise SystemExit(f'{rva:#x}: no end found for a leaf routine')


def size_of(binary, rva):
    return routine_size(binary, rva) if rva in binary.starts else leaf_size(binary, rva)


def record(binary, rva):
    """The routine's hash record. A routine whose bytes end in a jump table (the load fixup) cannot be decoded to its end;
    it is hooked and hash-checked only, so it carries no externals."""
    size = size_of(binary, rva)
    try:
        return routine_record(binary, rva, size)
    except SystemExit:
        return dict(rva=hex(rva), size=size, sha256=hashlib.sha256(binary.read(rva, size)).hexdigest(), externals=[])


def code_of(binary, rva):
    return body(binary, rva, size_of(binary, rva))


def targets(binary, rva):
    """Direct call and jump targets outside the routine itself."""
    size = size_of(binary, rva)
    out = []
    for i in code_of(binary, rva):
        if i.mnemonic in ('call', 'jmp') and i.op_str.startswith('0x'):
            t = int(i.op_str, 16)
            if not rva <= t < rva + size:
                out.append(t)
    return out


READER_MAX = 0x1c0   # the table readers are 101 to 435 bytes; the relation routines (689, 1,310) compute, they do not look up


def reader(binary, rva):
    """(data offset, count offset, element size, fallbacks) when rva is a table reader, else None."""
    if size_of(binary, rva) > READER_MAX:
        return None
    code = code_of(binary, rva)
    t = [text(i) for i in code]
    for k, s in enumerate(t):
        if not (s.startswith('cmp eax, dword ptr [') and s.endswith(']') and ' + 0x' in s and 'rip' not in s):
            continue
        count = disp(code[k])
        base = s.split('[')[1].split(' +')[0]
        loads = [code[j] for j in range(k + 1, min(k + 32, len(code))) if t[j].startswith('mov rax, qword ptr [' + base + ' + ')]
        if not loads or disp(loads[0]) != count - 0xc:
            continue
        rest = ' '.join(t[k:k + 36])
        element = 2 if '*2]' in rest else 1
        return disp(loads[0]), count, element, sorted(set(targets(binary, rva)))
    return None


def find_params(binary, search):
    calls = [int(i.op_str, 16) for i in direct_calls(code_of(binary, search))]
    twice = [c for c in set(calls) if calls.count(c) == 2]
    others = [c for c in set(calls) if calls.count(c) == 1]
    if len(twice) != 1 or len(others) != 1:
        raise SystemExit(f'search {search:#x}: expected one callee called twice (the parameters) and one other (the core)')
    code = code_of(binary, search)
    t = [text(i) for i in code]
    valid = None
    for k in range(len(t) - 3):
        if t[k] == 'mov rcx, qword ptr [rbx]' and t[k + 1].startswith('add rcx, ') and t[k + 2] == 'mov rax, qword ptr [rcx]' \
                and t[k + 3].startswith('call qword ptr [rax + '):
            valid = int(t[k + 1].split(', ')[1], 0), disp(code[k + 3])
    if valid is None:
        raise SystemExit("search: the fleet's validity test before the parameters not found")
    params = twice[0]
    end = 0
    sizes = {'byte': 1, 'word': 2, 'dword': 4, 'qword': 8}
    for i in code_of(binary, params):
        s = text(i)
        for width, n in sizes.items():
            if s.split(' ', 1)[0] in ('mov', 'or', 'and', 'xor') and s.split(' ', 1)[1].startswith(f'{width} ptr [rbx + ') or \
                    s.split(' ', 1)[1].startswith(f'{width} ptr [rbx]'):
                d = disp(i) if '+ ' in s.split(',')[0] else 0
                end = max(end, d + n)
    if not end:
        raise SystemExit(f'parameters {params:#x}: no store through its out pointer')
    return params, others[0], valid, end


def tree(binary, core, stop):
    """Every routine the core reaches by direct call, not entering allocators or a routine for which stop() holds."""
    seen, order, todo = set(), [], [core]
    while todo:
        r = todo.pop()
        if r in seen:
            continue
        seen.add(r)
        order.append(r)
        if r >= ALLOCATOR_FROM or (r != core and stop(r)):
            continue
        for t in targets(binary, r):
            span = binary.enclosing(t)
            if span and span[0] != t:   # a jump into the routine's own split chunk
                continue
            todo.append(t)
    return order


def walks_fleet_list(binary, rva):
    s = ' '.join(text(i) for i in code_of(binary, rva))
    return all(x in s for x in LIVE_FLEET_LIST)


def reads(binary, rva, needle):
    return any(needle in text(i) for i in code_of(binary, rva))


def find_rebuilder(binary, vector):
    found = set()
    for section in binary.pe.sections:
        if not section.Characteristics & 0x20000000:
            continue
        data = section.get_data()
        needle = struct.pack('<i', vector)
        at = data.find(needle)
        while at >= 0:
            for back in (3, 4):
                start = at - back
                ins = next(binary.cs.disasm(data[start:start + 7], section.VirtualAddress + start), None)
                if ins and ins.mnemonic == 'lea' and text(ins).endswith(f'[rcx + {vector:#x}]') and ins.size == back + 4:
                    reg = ins.op_str.split(',')[0]
                    follow = list(binary.cs.disasm(binary.read(ins.address + ins.size, 80), ins.address + ins.size))[:8]
                    if any(f.mnemonic == 'mov' and f.op_str.startswith(f'dword ptr [{reg} + 0x14], ') for f in follow):
                        span = binary.enclosing(ins.address)
                        if span:
                            found.add(span[0])
            at = data.find(needle, at + 1)
    if len(found) != 1:
        raise SystemExit(f'rebuilder of the vector at +{vector:#x}: expected one, found {[hex(f) for f in found]}')
    return found.pop()


def find_storm_writers(binary, field):
    needle = struct.pack('<i', field)
    writers = {}
    for section in binary.pe.sections:
        if not section.Characteristics & 0x20000000:
            continue
        data = section.get_data()
        at = data.find(needle)
        while at >= 0:
            # The longest decoding that holds the displacement (a REX prefix before the opcode is part of it).
            for back in (3, 2):
                start = at - back
                ins = next(binary.cs.disasm(data[start:start + 15], section.VirtualAddress + start), None)
                if not ins or ins.disp_offset != back:
                    continue
                if ins.mnemonic == 'mov' and ins.op_str.startswith('dword ptr [') and ins.op_str.split(',')[0].endswith(f'+ {field:#x}]'):
                    span = binary.enclosing(ins.address)
                    if span:
                        writers[span[0]] = ins
                break
            at = data.find(needle, at + 1)
    base = binary.pe.OPTIONAL_HEADER.ImageBase
    rdata = b''.join(s.get_data() for s in binary.pe.sections if s.Name.rstrip(b'\0') == b'.rdata')
    out = {}
    for rva, ins in writers.items():
        reg = ins.op_str.split('[')[1].split(' ')[0]
        stores = [i for i in code_of(binary, rva) if i.mnemonic == 'mov' and i.op_str.startswith(('qword ptr [' + reg + ' + ',
                                                                                                      'dword ptr [' + reg + ' + '))]
        if len(stores) >= 20:
            out.setdefault('constructor', []).append(rva)
            continue
        direct = callers(binary, rva)
        slots = rdata.count(struct.pack('<Q', base + rva))
        value = ins.op_str.split(', ')[1]
        if not direct and slots == 1:
            out.setdefault('storm_remove' if value == '0xffffffff' else 'storm_add', []).append(rva)
        elif direct:
            out.setdefault('load_fixup', []).append(rva)
        else:
            raise SystemExit(f'storm field writer {rva:#x}: neither a virtual nor called')
    for name in ('storm_add', 'storm_remove', 'load_fixup', 'constructor'):
        if len(out.get(name, [])) != 1:
            raise SystemExit(f'storm field writers: expected one {name}, found {[hex(r) for r in out.get(name, [])]}')
    return {k: v[0] for k, v in out.items()}


def keep_discover(binary, search, weekly):
    params, core, (valid_object, valid_slot), params_size = find_params(binary, search)
    variants = [t for t in sorted(set(targets(binary, core))) if t < ALLOCATOR_FROM and size_of(binary, t) > 2000]
    if len(variants) != 3:
        raise SystemExit(f'search core {core:#x}: expected three A* variants, found {[hex(v) for v in variants]}')
    # The expansions: each variant's callee that calls a lanes reader; the cost routine: the variants' common callee
    # that reads the storm field.
    expansions, costs = set(), []
    for v in variants:
        callees = set(targets(binary, v))
        costs.append({c for c in callees if c < ALLOCATOR_FROM and any(text(i).endswith('+ 0x12f8]') for i in code_of(binary, c))})
        for c in callees:
            if c < ALLOCATOR_FROM and any(reader(binary, t) and reader(binary, t)[2] == 1 for t in set(targets(binary, c))):
                expansions.add(c)
    common = set.intersection(*costs)
    if len(expansions) != 3 or len(common) != 1:
        raise SystemExit(f'variants: expected three expansions and one cost routine, found {sorted(map(hex, expansions))}, {sorted(map(hex, common))}')
    cost = common.pop()
    lanes = {t for e in expansions for t in targets(binary, e) if reader(binary, t) and reader(binary, t)[2] == 1}
    if len(lanes) != 1:
        raise SystemExit(f'expansions: expected one lanes reader, found {sorted(map(hex, lanes))}')
    lanes = lanes.pop()
    systems = [t for t in targets(binary, cost) if reader(binary, t) and reader(binary, t)[2] == 2]
    if len(systems) != 1:
        raise SystemExit(f'cost {cost:#x}: expected one systems reader')
    systems = systems[0]
    sys_fallbacks = reader(binary, systems)[3]
    if len(sys_fallbacks) != 1:
        raise SystemExit(f'systems reader {systems:#x}: expected one fallback (the mixed check)')
    mixed = sys_fallbacks[0]
    mixed_readers = [t for t in sorted(set(targets(binary, mixed))) if reader(binary, t) and reader(binary, t)[2] == 1]
    rel = [t for t in mixed_readers if reader(binary, t)[0] > 0x100]
    intel = [t for t in mixed_readers if reader(binary, t)[0] <= 0x100]
    if len(rel) != 1 or len(intel) != 1:
        raise SystemExit(f'mixed check {mixed:#x}: expected one relations reader and one intel reader')
    rel, intel = rel[0], intel[0]
    # The remembered systems: the mixed check's callee walking [rcx + DATA] by [rcx + COUNT] entries of 5 * 8 bytes.
    memory = None
    for t in set(targets(binary, mixed)):
        code = code_of(binary, t)
        s = [text(i) for i in code]
        if len(s) > 4 and s[1].startswith('mov r8, qword ptr [rcx + ') and s[3].startswith('movsxd rax, dword ptr [rcx + ') \
                and s[4] == 'lea rcx, [rax + rax*4]':
            memory = t, disp(code[1]), disp(code[3]), 0x28
    if not memory:
        raise SystemExit(f'mixed check {mixed:#x}: the remembered-system walk not found')
    # Flags, override bit and the intel debug byte: from the intel reader.
    code = code_of(binary, intel)
    s = [text(i) for i in code]
    debug = [k for k, x in enumerate(s) if x.startswith('cmp byte ptr [rip + ') and x.endswith(', 0')]
    if not debug or debug[0] > 4:
        raise SystemExit(f'intel reader {intel:#x}: the debug byte test does not open it')
    intel_global = rip(code[debug[0]])
    shifts = [k for k, x in enumerate(s) if x.startswith('shr rcx, ')]
    flag_loads = [k for k, x in enumerate(s) if x.startswith('mov rax, qword ptr [rbx + ') and s[k + 1].startswith('mov ecx, dword ptr [rax + ')]
    if len(shifts) != 2 or len(flag_loads) != 2 or {disp(code[k]) for k in flag_loads} != {disp(code[flag_loads[0]])}:
        raise SystemExit(f'intel reader {intel:#x}: expected two tests of one flags word')
    flags_object, flags_offset = disp(code[flag_loads[0]]), disp(code[flag_loads[0] + 1])
    full_bit, override_bit = (int(s[k].split(', ')[1], 0) for k in shifts)
    if 'mov r8b, 4' not in s:
        raise SystemExit(f'intel reader {intel:#x}: the full-intel answer not found')
    # The rule global: a systems-table reader (bit 2) whose out-of-range branch tests [rip + G] == 1.
    rule = None
    for e in expansions | {cost}:
        for t in set(targets(binary, e)):
            for c in [t] + list(set(targets(binary, t))):
                r = reader(binary, c)
                if not r or r[0:2] != reader(binary, systems)[0:2]:
                    continue
                for i in code_of(binary, c):
                    if text(i).startswith('cmp dword ptr [rip + ') and text(i).endswith(', 1'):
                        rule = rip(i)
    if rule is None:
        raise SystemExit('the systems reader with the rule global not found')
    # The storm field and table, from the cost routine.
    code = code_of(binary, cost)
    s = [text(i) for i in code]
    field = [disp(code[k]) for k, x in enumerate(s) if x.startswith('mov r8d, dword ptr [rdi + ')]
    table = [rip(code[k]) for k, x in enumerate(s) if x.startswith('mov rdx, qword ptr [rip + ') and k + 4 < len(s)
             and any(y.startswith('mov r8d, dword ptr [rdi + ') for y in s[k:k + 4])]
    if len(field) != 1 or len(table) != 1:
        raise SystemExit(f'cost {cost:#x}: the storm field and table not found')
    storm_field, storm_table = field[0], table[0]
    writers = find_storm_writers(binary, storm_field)
    # The rebuilders.
    nodes_data, nodes_count, _, _ = reader(binary, lanes)
    systems_data, systems_count, _, _ = reader(binary, systems)
    rel_data, rel_count, _, _ = reader(binary, rel)
    intel_data, intel_count, _, _ = reader(binary, intel)
    rebuilders = {name: find_rebuilder(binary, data - 8) for name, data in
                  (('rebuild_nodes', nodes_data), ('rebuild_systems', systems_data), ('rebuild_relations', rel_data))}
    # The tree and the live routines: walk from the core, entering neither a table reader nor the gateway check.
    gateway = {t for e in expansions for t in targets(binary, e) if reads(binary, t, GATEWAY_FIELD)}
    if len(gateway) != 1:
        raise SystemExit(f'expansions: expected one gateway check, found {sorted(map(hex, gateway))}')
    cache = {}
    is_reader = lambda r: cache.setdefault(r, reader(binary, r) is not None)
    walk = tree(binary, core, lambda r: r in gateway or is_reader(r) or (r < ALLOCATOR_FROM and walks_fleet_list(binary, r)))
    readers = {r for r in walk if is_reader(r)}
    if not {lanes, systems, rel, intel} <= readers:
        raise SystemExit('the tree misses one of the four named readers')
    fallbacks = {f for r in readers for f in reader(binary, r)[3]}
    scans = {r for r in walk if not is_reader(r) and r < ALLOCATOR_FROM and walks_fleet_list(binary, r)}
    live = (fallbacks - readers - {mixed}) | scans | gateway
    # A tree routine whose callees are all scans, and which is the tree's only caller of some of them, is marked in
    # their place: one entry instead of several, and none on a scan another feature already detours.
    wrappers = set()
    for w in walk:
        if w in readers or w >= ALLOCATOR_FROM:
            continue
        callees = {t for t in targets(binary, w) if t < ALLOCATOR_FROM}
        if not callees or not callees <= scans:
            continue
        only_here = {c for c in callees if all(c not in targets(binary, other) for other in walk if other != w)}
        if only_here:
            live = (live - only_here) | {w}
            wrappers.add(w)
    found = dict(params=record(binary, params), **{k: record(binary, v) for k, v in rebuilders.items()},
                 storm_add=record(binary, writers['storm_add']), storm_remove=record(binary, writers['storm_remove']),
                 load_fixup=record(binary, writers['load_fixup']),
                 live=[record(binary, r) for r in sorted(live)],
                 params_size=hex(params_size), fleet_valid_object=hex(valid_object), fleet_valid_slot=hex(valid_slot),
                 nodes_data=hex(nodes_data), nodes_count=hex(nodes_count), systems_data=hex(systems_data),
                 systems_count=hex(systems_count), relations_data=hex(rel_data), relations_count=hex(rel_count),
                 intel_data=hex(intel_data), intel_count=hex(intel_count), memory_data=hex(memory[1]),
                 memory_count=hex(memory[2]), memory_entry_size=hex(memory[3]), flags_object=hex(flags_object),
                 flags_offset=hex(flags_offset), intel_override_bit=override_bit, intel_global_rva=hex(intel_global),
                 system_rule_rva=hex(rule), storm_table_rva=hex(storm_table))
    evidence = dict(core=hex(core), variants=[hex(v) for v in variants], expansions=sorted(map(hex, expansions)),
                    cost=hex(cost), lanes_reader=hex(lanes), systems_reader=hex(systems), mixed_check=hex(mixed),
                    relations_reader=hex(rel), intel_reader=hex(intel), memory_walk=hex(memory[0]),
                    full_intel_bit=full_bit, storm_field=hex(storm_field), storm_constructor=hex(writers['constructor']),
                    readers=sorted(map(hex, readers)), fallbacks=sorted(map(hex, fallbacks)), scans=sorted(map(hex, scans)),
                    gateway=sorted(map(hex, gateway)), wrappers=sorted(map(hex, wrappers)),
                    tree=sorted(hex(r) for r in walk if r not in live and r not in readers))
    return found, evidence


KEEP_ROUTINES = ('params', 'rebuild_nodes', 'rebuild_systems', 'rebuild_relations', 'storm_add', 'storm_remove', 'load_fixup')
