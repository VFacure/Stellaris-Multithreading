"""Discovery report and test fixture for feature planet_icon_resources. Static only; the game is never launched.

    python tools/planet_icon_resources.py --exe <stellaris.exe> --expected-sha256 <hash> --output <report.json>
    python tools/planet_icon_resources.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json
                                          --output research/private/<id>

In the system view, every drawn frame updates one icon per planet of the shown system (`planet_map_icon`). The icon's
update calls the planet's resource virtual with the viewing country and three per-country tables, then compares the
tables with the ones it keeps and rebuilds its resource items only when they differ. The virtual walks every deposit
of the planet and, per deposit, scans every country. The feature computes those tables on the worker pool before the
icons' serial update loop, and the call takes them from that pass (src/planet_icon_resources.hpp).

Rules, checked on the executable:

- The icon's constructor: the one routine that loads the string `planet_map_icon` (NUL before and after it; a short
  literal may be loaded by lea, mov or a vector move, so every RIP-relative operand is searched). The maker: the one
  routine that calls the constructor directly. The helper: the maker's one jump out of its own range (a tail jump), and
  that jump is the helper's only reference in the code. The helper's instructions, with every global and callee
  replaced by its order of appearance, hash to HELPER_SHAPE.
- The icon's vtable: the constructor's `lea rax, [rip + X]` at CONSTRUCTOR_VTABLE_LOAD. Its slot 3 is the update the
  helper's loop calls (`call [rax + 0x18]`). The resources routine: the one direct callee of the update (all of its
  unwind chunks) whose instructions hash to one of RESOURCES_SHAPES. 4.6.0 and 4.6.1 share one shape; 4.6.2 keeps the
  viewing country in r15 (r14 before) and checks the planet's visibility with a direct call where the older builds
  made a virtual one, so its code from there to the first table is 6 bytes shorter (3 after an alignment nop) and its
  globals and callees are numbered one later from the country table on.
- REVIEWED_LINES (the helper) and each shape's lines name the lines the feature's layout was read from, and each is
  compared. The viewing country's register (viewer_register, as a MidContext index) is the shape's: it is loaded right
  after the viewer getter, read by both runs, and no instruction between the load and the end of the check run writes
  it.
- The runs the mid-routine hooks replace are whole instructions, 5 to 16 bytes, do not move rsp, and no branch of
  their routine lands inside one:
    fork   helper     `movsxd rbx,[rbp+0x14] ; test rbx,rbx ; jle EXIT`: the serial loop's set-up, after the prepare job
    end    helper     `inc rsi ; cmp rsi,rbx ; jl LOOP`: the loop's step; it is also where an unshown entry jumps
    serve  resources  `lea r8,[rbp+0xa8] ; mov rdx,VIEWER ; lea rcx,[r13+0x20]`: right before `call [rax+0xc8]`
    check  resources  `lea rdx,[rbp] ; mov rcx,VIEWER`: right after that call
- The call `call [rax + 0xc8]` is reached only from the `je` right after the four tables are made and zeroed.

The fixture planet_icon_resources.bin holds the helper and the resources routine.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

import capstone
from capstone import x86

from binary_query import Binary
from code_patches import rip_users, text_section
from extract_test_kernels import externals

ICON_TYPE = b'planet_map_icon'
HELPER_SHAPE = 'e24e47e554133baea1fa0b317e4061dd9a019df6aad2cdd94ca05fe580b8e4bd'
HELPER_SIZE = 0x1e7
CONSTRUCTOR_VTABLE_LOAD = 0x8b

# Offsets inside the routines; a shape fixes them.
HELPER_RUNS = dict(fork=(0x1b2, 9), end=(0x1d7, 8))
HELPER_POINTS = dict(loop=0x1bb, exit=0x1df, end_loop=0x1c0)
RESOURCES_RUNS = dict(serve=(0x3ca, 14), check=(0x3de, 7))
RESOURCES_POINTS = dict(call=0x3d8, after_call=0x3de, check_resume=0x3e5)
CALL_BLOCK, CALL_BRANCH = 0x3b9, 0x34e   # the call's block and the one branch to it

# The lines the layout in src/planet_icon_resources.hpp was read from: (routine, offset, normalized instruction). The
# helper's are the same on every build; the resources routine's are per shape (RESOURCES_SHAPES).
REVIEWED_LINES = (
    # The helper: the entry list and its count, the shown byte, the update's slot, the loop and its exit.
    ('helper', 0x13, 'mov rbp, rcx'), ('helper', 0x1ad, 'call EXTE2'),
    ('helper', 0x1b2, 'movsxd rbx, dword ptr [rbp + 0x14]'), ('helper', 0x1b6, 'test rbx, rbx'),
    ('helper', 0x1b9, 'jle +0x1df'), ('helper', 0x1c0, 'mov rax, qword ptr [rbp + 8]'),
    ('helper', 0x1c4, 'mov rcx, qword ptr [rax + rsi*8]'), ('helper', 0x1c8, 'cmp byte ptr [rcx + 0x8c], 0'),
    ('helper', 0x1cf, 'je +0x1d7'), ('helper', 0x1d1, 'mov rax, qword ptr [rcx]'),
    ('helper', 0x1d4, 'call qword ptr [rax + 0x18]'), ('helper', 0x1d7, 'inc rsi'), ('helper', 0x1da, 'cmp rsi, rbx'),
    ('helper', 0x1dd, 'jl +0x1c0'), ('helper', 0x1df, 'add rsp, 0x60'),
)
# The resources routine's lines at the same offset on every shape: the entry's planet through the planet table, the
# viewer getter, the second and third tables, their zeroing loops, the branch to the call and the call with its runs.
# {viewer} is the shape's viewer register, {allocator} its name for the tables' allocator vtable, {check} for the
# callee right after the check run.
RESOURCES_COMMON = (
    (0x2b, 'mov rbx, rcx'), (0x2e, 'mov rdx, qword ptr [G0]'),
    (0x3a, 'mov r8d, dword ptr [rcx + 0x708]'), (0x41, 'mov eax, r8d'),
    (0x44, 'and eax, 0xffffff'), (0x49, 'cmp eax, dword ptr [rdx + 0x20]'),
    (0x53, 'mov rax, qword ptr [rdx + 0x18]'), (0x57, 'mov r13, qword ptr [rax + rcx*8 + 8]'),
    (0x61, 'cmp dword ptr [r13 + 0x18], r8d'), (0x67, 'mov r13, qword ptr [G1]'),
    (0x6e, 'mov rcx, qword ptr [G2]'), (0x75, 'call EXTE3'), (0x7a, 'mov {viewer}, rax'),
    # The second table (r9 at the call).
    (0x20c, 'lea rax, [rbp + 0x40]'), (0x210, 'mov qword ptr [rbp + 0x38], rax'),
    (0x214, 'lea rax, [rbp + 0x58]'), (0x218, 'mov qword ptr [rbp + 0x50], rax'),
    (0x21c, 'lea rax, [{allocator}]'), (0x223, 'mov qword ptr [rbp + 0x58], rax'),
    (0x227, 'mov qword ptr [rbp + 0x60], rdx'), (0x22b, 'mov dword ptr [rbp + 0x68], r8d'),
    (0x22f, 'mov qword ptr [rbp + 0x40], rdx'), (0x233, 'mov dword ptr [rbp + 0x48], r8d'),
    (0x237, 'mov dword ptr [rbp + 0x4c], r8d'),
    # The third (the fifth argument).
    (0x28c, 'lea rax, [rbp + 0x78]'), (0x290, 'mov qword ptr [rbp + 0x70], rax'),
    (0x294, 'lea rax, [rbp + 0x90]'), (0x29b, 'mov qword ptr [rbp + 0x88], rax'),
    (0x2a2, 'lea rax, [{allocator}]'), (0x2a9, 'mov qword ptr [rbp + 0x90], rax'),
    (0x2b0, 'mov qword ptr [rbp + 0x98], rdx'), (0x2b7, 'mov dword ptr [rbp + 0xa0], r8d'),
    (0x2be, 'mov qword ptr [rbp + 0x78], rdx'), (0x2c2, 'mov dword ptr [rbp + 0x80], r8d'),
    (0x2c9, 'mov dword ptr [rbp + 0x84], r8d'),
    # The zeroing loops of the second and third allocas, and the branch to the call.
    (0x200, 'mov qword ptr [rdx + rax*8], r9'), (0x280, 'mov qword ptr [rdx + rax*8], r9'),
    (0x34b, 'test r12b, r12b'), (0x34e, 'je +0x3b9'),
    # The call and the two runs around it.
    (0x3b9, 'mov rax, qword ptr [r13 + 0x20]'), (0x3bd, 'lea rcx, [rbp + 0x70]'),
    (0x3c1, 'mov qword ptr [rsp + 0x20], rcx'), (0x3c6, 'lea r9, [rbp + 0x38]'),
    (0x3ca, 'lea r8, [rbp + 0xa8]'), (0x3d1, 'mov rdx, {viewer}'),
    (0x3d4, 'lea rcx, [r13 + 0x20]'), (0x3d8, 'call qword ptr [rax + 0xc8]'),
    (0x3de, 'lea rdx, [rbp]'), (0x3e2, 'mov rcx, {viewer}'), (0x3e5, 'call EXT{check}'),
)


def first_table(load, zero, table, country, allocator):
    """The country count (loaded at `load`), the zeroing loop of the first alloca (its store at `zero`) and the first
    table (r8 at the call) made over it (from `table` on)."""
    return ((load, f'mov rdi, qword ptr [{country}]'), (load + 7, 'movsxd r9, dword ptr [rdi + 0x64]'),
            (zero, 'mov qword ptr [rdx + rax*8], r8'),
            (table, 'lea rax, [rbp + 0xb0]'), (table + 0x7, 'mov qword ptr [rbp + 0xa8], rax'),
            (table + 0xe, 'lea rax, [rbp + 0xc8]'), (table + 0x15, 'mov qword ptr [rbp + 0xc0], rax'),
            (table + 0x1c, f'lea rax, [{allocator}]'), (table + 0x23, 'mov qword ptr [rbp + 0xc8], rax'),
            (table + 0x2a, 'mov qword ptr [rbp + 0xd0], rdx'), (table + 0x31, 'mov dword ptr [rbp + 0xd8], r9d'),
            (table + 0x38, 'mov qword ptr [rbp + 0xb0], rdx'), (table + 0x3f, 'mov dword ptr [rbp + 0xb8], r9d'),
            (table + 0x46, 'mov dword ptr [rbp + 0xbc], r9d'))


def resources_variant(viewer, country, allocator, check, first):
    names = dict(viewer=viewer, allocator=allocator, check=check)
    lines = {offset: line.format(**names) for offset, line in RESOURCES_COMMON}
    lines.update(first_table(*first, country, allocator))
    return dict(viewer=viewer, lines=lines,
                globals=dict(planet_table_global='G0', viewer_global='G2', viewer_getter='E3',
                             country_table_global=country, table_allocator_vtable=allocator))


# The reviewed shapes of the resources routine. The first table's block moved: 4.6.2's direct visibility call is 6
# bytes shorter than the virtual call it replaced, and a 3-byte alignment nop before the first zeroing loop's body
# takes half of that back, so from the second table on the offsets agree again.
RESOURCES_SHAPES = {
    # 4.6.0 and 4.6.1: the viewer in r14.
    '4c15977aa45791b8ffc97ceaed513c1d21a8eec3c755da787ca1305f46fcd39f':
        resources_variant('r14', country='G7', allocator='G9', check='E10', first=(0x119, 0x163, 0x173)),
    # 4.6.2: the viewer in r15; the visibility call E7 names everything after it one later.
    'ee19a628a2ee5a7608b3d8a413f2c0afa6306e1e2630265bd608a8ad8ffbb48c':
        resources_variant('r15', country='G8', allocator='G10', check='E11', first=(0x113, 0x160, 0x170)),
}
REGISTER_NUMBER = dict(r14=14, r15=15)   # the shapes' viewer registers in MidContext's order (src/mid_hook.hpp)


def rip_target(ins):
    for op in ins.operands:
        if op.type == capstone.CS_OP_MEM and op.mem.base == x86.X86_REG_RIP:
            return ins.address + ins.size + op.mem.disp
    return None


def normalized(binary, begin, end):
    """The routine's instructions with each global and callee named by its order of first appearance (G0, E1, ...) and
    each inner branch by its target's offset: (lines as {offset: text}, names as {name: address}, instructions)."""
    ins = list(binary.cs.disasm(binary.read(begin, end - begin), begin))
    if sum(i.size for i in ins) != end - begin:
        raise SystemExit(f'{begin:#x}: incomplete decode')
    names, lines = {}, {}
    for i in ins:
        text = f'{i.mnemonic} {i.op_str}'.strip()
        target = rip_target(i)
        if target is not None:
            name = names.setdefault(target, f'G{len(names)}')
            a = text.index('[rip')
            text = text[:a] + f'[{name}]' + text[text.index(']', a) + 1:]
        elif (i.mnemonic.startswith('j') or i.mnemonic == 'call') and i.operands[0].type == capstone.CS_OP_IMM:
            goal = i.operands[0].imm
            if begin <= goal < end:
                text = f'{i.mnemonic} +{goal - begin:#x}'
            else:
                text = f'{i.mnemonic} EXT' + names.setdefault(goal, f'E{len(names)}')
        lines[i.address - begin] = text
    return lines, {name: address for address, name in names.items()}, ins


def shape(lines):
    return hashlib.sha256('\n'.join(lines[k] for k in sorted(lines)).encode()).hexdigest()


def describe(binary, rva, size):
    code = binary.read(rva, size)
    return dict(rva=hex(rva), size=size, sha256=hashlib.sha256(code).hexdigest(),
                externals=[dict(kind=k, offset=hex(o), target=hex(t)) for k, o, t in externals(binary, code, rva)])


def direct_callers(binary, text_rva, text, target):
    """Addresses of the decoded `call rel32` instructions to `target`."""
    sites = []
    k = text.find(b'\xe8')
    while k >= 0:
        if k + 5 <= len(text) and text_rva + k + 5 + struct.unpack_from('<i', text, k + 1)[0] == target:
            at = text_rva + k
            span = binary.enclosing(at)
            if span and any(i.address == at for i in binary.cs.disasm(binary.read(span[0], span[1] - span[0]), span[0])):
                sites.append(at)
        k = text.find(b'\xe8', k + 1)
    return sites


def branch_refs(text_rva, text, target):
    """Offsets of `jmp/call rel32` and `jcc rel32` byte patterns whose target is `target` (candidates, not decoded)."""
    found = []
    for op, size in ((b'\xe8', 5), (b'\xe9', 5)):
        k = text.find(op)
        while k >= 0:
            if k + size <= len(text) and text_rva + k + size + struct.unpack_from('<i', text, k + 1)[0] == target:
                found.append(text_rva + k)
            k = text.find(op, k + 1)
    k = text.find(b'\x0f')
    while k >= 0:
        if k + 6 <= len(text) and 0x80 <= text[k + 1] <= 0x8f and \
                text_rva + k + 6 + struct.unpack_from('<i', text, k + 2)[0] == target:
            found.append(text_rva + k)
        k = text.find(b'\x0f', k + 1)
    return found


def check_run(name, begin, lines, ins, offset, length):
    """The run is whole instructions that do not move rsp, and no branch of the routine lands inside it."""
    inside = [i for i in ins if offset <= i.address - begin < offset + length]
    if not inside or inside[0].address - begin != offset or sum(i.size for i in inside) != length or not 5 <= length <= 16:
        raise SystemExit(f'{name}: the run is not whole instructions of 5 to 16 bytes')
    for i in inside:
        if i.mnemonic in ('push', 'pop', 'call', 'ret', 'enter', 'leave') or \
                (i.operands and i.operands[0].type == capstone.CS_OP_REG and i.operands[0].reg == x86.X86_REG_RSP):
            raise SystemExit(f'{name}: the run moves rsp at {i.address:#x}')
    for i in ins:
        if (i.mnemonic.startswith('j') or i.mnemonic == 'call') and i.operands and \
                i.operands[0].type == capstone.CS_OP_IMM and offset < i.operands[0].imm - begin < offset + length:
            raise SystemExit(f'{name}: the branch at {i.address:#x} lands inside the run')


def primary_chunks(binary, start):
    """The unwind entries whose chained primary function is `start`."""
    parent = {}
    for e in binary.pe.DIRECTORY_ENTRY_EXCEPTION:
        ui = getattr(e, 'unwindinfo', None)
        if ui is not None and ui.Flags & 4 and getattr(ui, 'FunctionEntry', None):
            parent[e.struct.BeginAddress] = ui.FunctionEntry

    def primary(x):
        seen = 0
        while x in parent and seen < 16:
            x, seen = parent[x], seen + 1
        return x
    return sorted((s, e) for s, e in binary.functions if primary(s) == start)


def icon_string_rva(binary):
    at = binary.data.find(b'\0' + ICON_TYPE + b'\0')
    if at < 0 or binary.data.find(b'\0' + ICON_TYPE + b'\0', at + 1) >= 0:
        raise SystemExit('the planet_map_icon string is missing or not unique')
    return binary.pe.get_rva_from_offset(at + 1)


def main_discovery(binary):
    text_rva, text = text_section(binary)
    users = {binary.enclosing(r) for r, _, _ in rip_users(binary, text_rva, text, icon_string_rva(binary))}
    if len(users) != 1 or None in users:
        raise SystemExit(f'constructor: {len(users)} routines load the planet_map_icon string (expected 1)')
    constructor, constructor_end = users.pop()
    makers = {binary.enclosing(c) for c in direct_callers(binary, text_rva, text, constructor)}
    if len(makers) != 1 or None in makers:
        raise SystemExit(f'maker: {len(makers)} routines call the constructor (expected 1)')
    maker, maker_end = makers.pop()
    jumps = [i for i in binary.cs.disasm(binary.read(maker, maker_end - maker), maker)
             if i.mnemonic == 'jmp' and i.operands[0].type == capstone.CS_OP_IMM and
             not maker <= i.operands[0].imm < maker_end]
    if len(jumps) != 1:
        raise SystemExit(f'maker: {len(jumps)} jumps out of its range (expected 1, the tail jump to the helper)')
    helper = jumps[0].operands[0].imm
    if branch_refs(text_rva, text, helper) != [jumps[0].address]:
        raise SystemExit('helper: referenced from somewhere other than the maker\'s tail jump')
    chunks = primary_chunks(binary, helper)
    if not chunks or chunks[0][0] != helper or chunks[-1][1] - helper != HELPER_SIZE or \
            any(a[1] != b[0] for a, b in zip(chunks, chunks[1:])):
        raise SystemExit('helper: its unwind chunks are not one contiguous run of the reviewed size')
    hlines, hnames, hins = normalized(binary, helper, helper + HELPER_SIZE)
    if shape(hlines) != HELPER_SHAPE:
        raise SystemExit('helper: its instructions do not have the reviewed shape; review tools/planet_icon_resources.py')
    # The icon's vtable, loaded by the constructor, and its slot 3, the update.
    load = next((i for i in binary.cs.disasm(binary.read(constructor + CONSTRUCTOR_VTABLE_LOAD, 16),
                                             constructor + CONSTRUCTOR_VTABLE_LOAD)), None)
    if load is None or load.mnemonic != 'lea' or load.op_str.split(',')[0] != 'rax' or rip_target(load) is None:
        raise SystemExit('constructor: no `lea rax, [rip + vtable]` where the reviewed constructor loads the icon vtable')
    vtable = rip_target(load)
    base = binary.pe.OPTIONAL_HEADER.ImageBase
    slots = [struct.unpack('<Q', binary.read(vtable + 8 * k, 8))[0] - base for k in range(4)]
    update = slots[3]
    if binary.enclosing(update) is None or binary.enclosing(update)[0] != update:
        raise SystemExit('vtable: slot 3 is not a routine start')
    callees = set()
    for s, e in primary_chunks(binary, update):
        for i in binary.cs.disasm(binary.read(s, e - s), s):
            if i.mnemonic == 'call' and i.operands[0].type == capstone.CS_OP_IMM:
                callees.add(i.operands[0].imm)
    found = []
    for c in sorted(callees):
        span = binary.enclosing(c)
        if span and span[0] == c:
            lines, names, ins = normalized(binary, span[0], span[1])
            if shape(lines) in RESOURCES_SHAPES:
                found.append((span[0], span[1], lines, names, ins))
    if len(found) != 1:
        raise SystemExit(f'resources: {len(found)} direct callees of the update have a reviewed shape (expected 1)')
    resources, resources_end, rlines, rnames, rins = found[0]
    resources_shape = shape(rlines)
    variant = RESOURCES_SHAPES[resources_shape]
    reviewed = list(REVIEWED_LINES) + [('resources', offset, line) for offset, line in sorted(variant['lines'].items())]
    for routine, offset, expected in reviewed:
        got = (hlines if routine == 'helper' else rlines).get(offset)
        if got != expected:
            raise SystemExit(f'{routine}+{offset:#x}: reviewed `{expected}`, found `{got}`')
    # The viewing country stays in its register from the load after the getter to the end of the check run.
    viewer = variant['viewer']
    load = next(offset for offset, line in variant['lines'].items() if line == f'mov {viewer}, rax')
    widths = {viewer, viewer + 'd', viewer + 'w', viewer + 'b'}
    for i in rins:
        if load < i.address - resources < RESOURCES_POINTS['check_resume'] and \
                widths & {i.reg_name(r) for r in i.regs_access()[1]}:
            raise SystemExit(f'resources: {i.address:#x} writes the viewer register {viewer} before the check run ends')
    # The call's block is reached only from the branch right after the tables are made.
    into = [i for i in rins if (i.mnemonic.startswith('j') or i.mnemonic == 'call') and i.operands and
            i.operands[0].type == capstone.CS_OP_IMM and
            resources + CALL_BLOCK <= i.operands[0].imm <= resources + RESOURCES_POINTS['call']]
    if [i.address - resources for i in into] != [CALL_BRANCH]:
        raise SystemExit('resources: the call is reached from somewhere other than the branch after the tables')
    result = dict(helper=describe(binary, helper, HELPER_SIZE),
                  resources=describe(binary, resources, resources_end - resources),
                  shape=dict(helper=HELPER_SHAPE, resources=resources_shape),
                  constructor=hex(constructor), maker=hex(maker), tail_jump=hex(jumps[0].address),
                  entry_vtable=hex(vtable), update=hex(update), viewer_register=REGISTER_NUMBER[viewer])
    for key, name in variant['globals'].items():
        result[key] = hex(rnames[name])
    for key, (offset, length) in HELPER_RUNS.items():
        check_run(f'helper.{key}', helper, hlines, hins, offset, length)
        result[key] = dict(site=hex(helper + offset), length=length, original=binary.read(helper + offset, length).hex())
    for key, (offset, length) in RESOURCES_RUNS.items():
        check_run(f'resources.{key}', resources, rlines, rins, offset, length)
        result[key] = dict(site=hex(resources + offset), length=length,
                           original=binary.read(resources + offset, length).hex())
    for key, offset in HELPER_POINTS.items():
        if offset not in hlines:
            raise SystemExit(f'helper.{key}: +{offset:#x} is not an instruction')
        result[key] = hex(helper + offset)
    for key, offset in RESOURCES_POINTS.items():
        if offset not in rlines:
            raise SystemExit(f'resources.{key}: +{offset:#x} is not an instruction')
        result[key] = hex(resources + offset)
    return result


KIND_CODES = dict(call=0, jump=1, rip=2, gs=3)
FIXTURE_ROUTINES = ('helper', 'resources')
RESOURCES_GLOBALS = ('planet_table_global', 'viewer_global', 'viewer_getter', 'country_table_global',
                     'table_allocator_vtable')
REVIEWED_KEYS = ('shape', 'entry_vtable', 'update', 'viewer_register', *RESOURCES_GLOBALS, *HELPER_RUNS, *RESOURCES_RUNS,
                 *HELPER_POINTS, *RESOURCES_POINTS)


def fixture(binary, manifest_path, output):
    """planet_icon_resources.bin: b'SMTPIR01'; the routine count; per routine (helper, resources): rva, size, bytes,
    the external count, then per external its kind (0 call, 1 jump, 2 rip, 3 gs), offset and target."""
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    reviewed = manifest['planet_icon_resources']
    found = main_discovery(binary)
    for key in REVIEWED_KEYS + FIXTURE_ROUTINES:
        if reviewed[key] != found[key]:
            raise SystemExit(f'planet_icon_resources.{key}: the reviewed manifest says {reviewed[key]}, the code {found[key]}')
    data = bytearray(b'SMTPIR01' + struct.pack('<I', len(FIXTURE_ROUTINES)))
    for name in FIXTURE_ROUTINES:
        r = reviewed[name]
        rva, size = int(r['rva'], 16), r['size']
        data += struct.pack('<QI', rva, size) + binary.read(rva, size) + struct.pack('<I', len(r['externals']))
        for e in r['externals']:
            data += struct.pack('<IIQ', KIND_CODES[e['kind']], int(e['offset'], 16), int(e['target'], 16))
    output.mkdir(parents=True, exist_ok=True)
    (output / 'planet_icon_resources.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='planet_icon_resources.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'planet_icon_resources_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8',
                                                               newline='\n')
    print('Wrote planet_icon_resources.bin; game was not launched')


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
    report = dict(executable_sha256=binary.sha256, game_launched=False, status='discovery report, not a manifest',
                  planet_icon_resources=main_discovery(binary))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    s = report['planet_icon_resources']
    print(f'helper {s["helper"]["rva"]}, resources {s["resources"]["rva"]}, serve {s["serve"]["site"]}; wrote {args.output}')


if __name__ == '__main__':
    main()
