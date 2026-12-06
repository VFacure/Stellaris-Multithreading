"""Discovery report, manifest section and test fixture for feature strike_target_lists. Static only; the game is never
launched.

    python tools/strike_target_lists.py --exe <stellaris.exe> --expected-sha256 <hash> --output <report.json>
    python tools/strike_target_lists.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json --write
    python tools/strike_target_lists.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json
                                        --output research/private/<id>

Ten times a game day the strike craft pass runs every strike craft's target check on the worker pool. When a craft
needs a new target, the check calls the target search, and the search first builds two candidate lists from its
carrier's fleet: for every fleet in that fleet's combat list, one of the listed fleet's two id arrays, appended into an
engine vector. Every craft of the fleet builds the same two lists again. The feature builds them once per fleet before
the pass and gives each search its own engine allocation holding them (src/strike_target_lists.hpp).

Rules, checked on the executable:

- The manager is strike_craft_speed's (tools/strike_craft_speed.py). At PASS_CALL it calls the pass with
  `mov [rsp + 0x78], rcx ; lea rcx, [rsp + 0x78] ; call PASS`, PASS's only direct caller. PASS reads no argument past
  the four registers: above its home area it only writes its caller's outgoing area (as scratch, up to
  PASS_OUTGOING_AREA, which the manager reserves too) and takes the address of what it wrote.
- The builders are the only routines loading a fleet's array count at ARRAY_A + 12 or ARRAY_B + 12; each has its
  reviewed shape (the vector's vtable, the fleet table and the default fleet as globals, one append). The search is the
  only routine calling both, and it calls them first, with the fleet in rcx and its two frame vectors in rdx.
- The search has its reviewed shape. Its frame vectors are used only as REVIEWED_VECTOR_USES says: the builders fill
  them, the scans and the exits read their data and size, the exits reset their vtable and size and free their data
  when it is not null; their capacity is never read, and nothing reaches them from rsp. Its C++ unwind data destroys
  each with the engine's vector destructor (DTOR), and the builders' calls run in the states that destroy nothing
  (builder a) or only vector a (builder b).
- The target check is the one caller of the search with its reviewed lines. It looks its owner's fleet up, in the
  builders' fleet table with their default fleet, as REVIEWED_LINES says, and calls the search at SEARCH_CALL; the
  search returns to CHECK_RETURN. The search
  finds that return address SEARCH_RETURN_SLOT bytes above the return address of a call it makes (its frame).
- The target check's callers are the pass's two per-item loops, each passing the craft's owner as the pass's tables
  give it (REVIEWED_LOOP_LINES).
- The append grows through a stub that jumps to operator new (NEW, reviewed shape); the search and DTOR free through
  one stub, a jump to the global free.

The fixture strike_target_lists.bin holds the routines and the data the model-world test runs.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

import capstone
from capstone import x86

from binary_query import Binary
from code_patches import text_section
from ship_step_skip import extent
from strike_craft_speed import describe, direct_callers, main_discovery as speed_discovery, normalized, rip_target, shape

ARRAY_A, ARRAY_B = 0x920, 0x940     # a fleet's two id arrays (their counts 12 bytes after); its combat list at 0x7a8
PASS_CALL = 0x40                    # in the manager: its call of the pass
SEARCH_CALL_A, SEARCH_CALL_B = 0x39, 0x46   # in the search: its builder calls
SEARCH_CALL = 0x1ea                 # in the target check: its search call
CHECK_RETURN = 0x1ef                # in the target check: the search's return address
SEARCH_RETURN_SLOT = 0xc0           # from a callee's return address slot to the search's own (its frame)
VECTOR_A, VECTOR_B = -0x20, -0x38   # the search's two vectors, from its rbp
VTABLE, DATA, CAPACITY, SIZE = 0x0, 0x8, 0x10, 0x14   # an engine id vector's fields
DEALLOCATE_SLOT = 3                 # the vector vtable's deallocate
STACK_ARGUMENTS = 0x28              # a routine's stack arguments start this far above its entry rsp
PASS_OUTGOING_AREA = 0x30           # the outgoing area the wrapper's call of the pass reserves (six arguments)

SHAPES = dict(
    pass_routine='92f3edce07ceeab9aa306fb84b9b90f9bc78a1fe5b9adcc9a4b2111233c059bb',
    check='8390b7e40c9319f631e7c0f26a2e7a1bd55f8808d7cf733dc4efd669997a45bc',
    search='425521885ec6f97d49b2cd3484078ba7559d65881203c23ddad07ada575089a7',
    builder_a='bea9b274e29ed000fd800c607908460720057f3cf61ef03abe7e7511ad1f83f9',
    builder_b='8ac63b202aa3befbfd16beae73605556fa14a98151e7f19e46e6cb1d5dbdea1a',
    append='097bc9e7a388934998467247ec80157c249c5269298f223c1feb771c6cb0aa9a',
    new='d5e1d8a58fb00e465cfb50461f0bb1ffe4fceabd62d9490cb0b095c21a59f2f6',
    dtor='78e17ffc84d278cbd3bb874d7231940f6b19150836fb557f6acfc8cc6de6640c',
    distance='3c827cca07c73070e14dd7c1535800a2376d88159783ceba8eeddb06bedbc980',
    deallocate='defef47deafb69997b154b0137a1d3224b8bef67c30a554d9bc2613b414c7075',
    rotate='4edfc8bc700ab7b7713b08eec2e26a3c516efcb415162a7be079d68ff6013e36',
)

REVIEWED_LINES = (
    ('manager', 0x17, 'mov r8d, dword ptr [rcx + 0x1c]'),
    ('manager', 0x36, 'mov qword ptr [rsp + 0x78], rcx'), ('manager', 0x3b, 'lea rcx, [rsp + 0x78]'),
    ('check', 0xd, 'cmp dword ptr [r8 + 0x1078], -1'), ('check', 0x18, 'mov rsi, r8'),
    ('check', 0x19b, 'mov rdx, qword ptr [G3]'), ('check', 0x1ae, 'mov r8d, dword ptr [rsi + 0xa58]'),
    ('check', 0x1b5, 'mov eax, r8d'), ('check', 0x1b8, 'and eax, 0xffffff'),
    ('check', 0x1bd, 'cmp eax, dword ptr [rdx + 0x20]'), ('check', 0x1c2, 'mov ecx, eax'),
    ('check', 0x1c4, 'mov rax, qword ptr [rdx + 0x18]'), ('check', 0x1c8, 'add rcx, rcx'),
    ('check', 0x1cb, 'mov rdx, qword ptr [rax + rcx*8 + 8]'), ('check', 0x1d0, 'test rdx, rdx'),
    ('check', 0x1d5, 'cmp dword ptr [rdx + 0x30], r8d'), ('check', 0x1db, 'mov rdx, qword ptr [G4]'),
    ('check', 0x1e2, 'mov r8, r14'), ('check', 0x1e5, 'lea rcx, [rsp + 0x30]'),
    ('search', 0x2c, 'mov rbx, rdx'), ('search', 0x32, 'lea rdx, [rbp - 0x20]'), ('search', 0x36, 'mov rcx, rbx'),
    ('search', 0x3f, 'lea rdx, [rbp - 0x38]'), ('search', 0x43, 'mov rcx, rbx'),
    ('builder_a', 0x1d, 'lea rax, [G0]'), ('builder_a', 0x24, 'mov qword ptr [rdi], rax'),
    ('builder_a', 0x27, 'mov qword ptr [rdi + 8], rdx'), ('builder_a', 0x2b, 'mov qword ptr [rdi + 0x10], rdx'),
    ('builder_a', 0x37, 'mov rbx, qword ptr [rcx + 0x7a8]'), ('builder_a', 0x3e, 'movsxd rsi, dword ptr [rcx + 0x7b4]'),
    ('builder_a', 0x51, 'mov r8, qword ptr [G1]'), ('builder_a', 0x5d, 'mov ecx, dword ptr [rbx + 8]'),
    ('builder_a', 0x7e, 'cmp dword ptr [r8 + 0x30], ecx'), ('builder_a', 0x84, 'mov r8, qword ptr [G2]'),
    ('builder_a', 0x8b, 'mov r9d, dword ptr [r8 + 0x92c]'), ('builder_a', 0x92, 'mov r8, qword ptr [r8 + 0x920]'),
    ('builder_a', 0x99, 'mov edx, dword ptr [rdi + 0x14]'),
    ('builder_b', 0x25, 'lea rax, [G0]'), ('builder_b', 0x3f, 'mov eax, dword ptr [rcx + 0x7b4]'),
    ('builder_b', 0x5c, 'mov rax, qword ptr [rbp + 0x7a8]'), ('builder_b', 0x63, 'mov ecx, dword ptr [rax + rdi + 8]'),
    ('builder_b', 0x85, 'cmp dword ptr [r8 + 0x30], ecx'),
    ('builder_b', 0x92, 'mov r9d, dword ptr [r8 + 0x94c]'), ('builder_b', 0x99, 'mov r8, qword ptr [r8 + 0x940]'),
    ('builder_b', 0xa0, 'mov edx, dword ptr [rbx + 0x14]'),
    ('dtor', 0x6, 'lea rax, [G0]'), ('dtor', 0xd, 'mov dword ptr [rcx + 0x14], 0'), ('dtor', 0x14, 'mov qword ptr [rcx], rax'),
    ('dtor', 0x1a, 'mov rcx, qword ptr [rcx + 8]'), ('dtor', 0x1e, 'test rcx, rcx'),
    ('dtor', 0x28, 'mov qword ptr [rbx + 8], 0'),
)
# The search's uses of its two vectors: (offset from rbp, access) -> how many instructions. 'read' and 'write' are a
# field's loads and stores; 'address' is the `lea` handing the vector to its builder.
REVIEWED_VECTOR_USES = {
    (VECTOR_A, 'address'): 1, (VECTOR_A + DATA, 'read'): 4, (VECTOR_A + SIZE, 'read'): 1,
    (VECTOR_A, 'write'): 2, (VECTOR_A + SIZE, 'write'): 2,
    (VECTOR_B, 'address'): 1, (VECTOR_B + DATA, 'read'): 4, (VECTOR_B + SIZE, 'read'): 1,
    (VECTOR_B, 'write'): 3, (VECTOR_B + SIZE, 'write'): 3, (VECTOR_B + DATA, 'write'): 2,
}
# The two per-item loops' lines from the craft to the target check's arguments, by their distance to the check's call.
# {c} is the loop's craft register (rdi in one loop, rsi in the other).
REVIEWED_LOOP_LINES = (
    (-0x46, 'mov r9d, dword ptr [{c} + 0xc0]'), (-0x1f, 'cmp dword ptr [r8 + 0x18], r9d'),
    (-0x12, 'mov rdx, qword ptr [{c} + 0x130]'), (-0xb, 'lea r9, [{c} + 0x28]'), (-0x7, 'lea rcx, [{c} + 0x88]'),
)


def reviewed(binary, begin, end, label):
    lines, names, ins = normalized(binary, begin, end)
    if SHAPES[label] is not None and shape(lines) != SHAPES[label]:
        raise SystemExit(f'{label}: its instructions do not have the reviewed shape ({shape(lines)}); '
                         'review tools/strike_target_lists.py')
    return lines, names, ins


def callee(lines, names, offset, label):
    text = lines.get(offset, '')
    if not text.startswith('call EXT'):
        raise SystemExit(f'{label}+{offset:#x}: `{text}` is not a direct call')
    return names[text[len('call EXT'):]]


def callees(lines, names):
    return [names[t[len('call EXT'):]] for _, t in sorted(lines.items()) if t.startswith('call EXT')]


def jump_stub(binary, at, label):
    """`at` holds `jmp rel32`: its target."""
    i = next(binary.cs.disasm(binary.read(at, 5), at), None)
    if i is None or i.mnemonic != 'jmp' or i.size != 5 or i.operands[0].type != capstone.CS_OP_IMM:
        raise SystemExit(f'{label} {at:#x}: not a five-byte jump')
    return i.operands[0].imm


def routine_at(binary, begin, label):
    span = binary.enclosing(begin)
    if not span or span[0] != begin:
        raise SystemExit(f'{label} {begin:#x}: not a routine start')
    return extent(binary, begin)


def stack_argument_area(begin, ins):
    """How far above its home area the pass reaches into its caller's frame, in bytes from its entry rsp + 8 (the
    outgoing area its caller must reserve), proving that it only writes there or takes the address of what it wrote: it
    reads no argument past the four registers. The prologue is home-area stores, pushes, `lea rbp, [rsp - X]` and
    `sub rsp, Y`; the body moves rsp only in an epilogue (an `add`, `lea` or `mov` of rsp, then pops and `ret`)."""
    k = 0
    while ins[k].mnemonic == 'mov' and ins[k].operands[0].type == capstone.CS_OP_MEM and \
            ins[k].operands[0].mem.base == x86.X86_REG_RSP:
        if not 8 <= ins[k].operands[0].mem.disp < STACK_ARGUMENTS:
            raise SystemExit(f'pass+{ins[k].address - begin:#x}: a prologue store outside the home area')
        k += 1
    pushes = 0
    while ins[k].mnemonic == 'push':
        pushes += 1
        k += 1
    lea, sub = ins[k], ins[k + 1]
    if lea.mnemonic != 'lea' or lea.operands[0].reg != x86.X86_REG_RBP or lea.operands[1].mem.base != x86.X86_REG_RSP or \
            sub.mnemonic != 'sub' or sub.operands[0].reg != x86.X86_REG_RSP or sub.operands[1].type != capstone.CS_OP_IMM:
        raise SystemExit(f'pass+{lea.address - begin:#x}: not the reviewed frame setup')
    rbp_at = -8 * pushes + lea.operands[1].mem.disp
    rsp_at = -8 * pushes - sub.operands[1].imm
    reach, epilogue, written = STACK_ARGUMENTS, False, set()
    for i in ins[k + 2:]:
        if x86.X86_REG_RSP in i.regs_access()[1] and i.mnemonic not in ('call', 'ret', 'push', 'pop'):
            if i.mnemonic not in ('add', 'lea', 'mov'):
                raise SystemExit(f'pass+{i.address - begin:#x}: rsp moves in the body')
            epilogue = True
            continue
        if i.mnemonic == 'push' or (i.mnemonic == 'pop' and not epilogue):
            raise SystemExit(f'pass+{i.address - begin:#x}: a push or pop in the body')
        if i.mnemonic in ('ret', 'jmp'):
            epilogue = False
            continue
        if epilogue:
            continue
        for n, op in enumerate(i.operands):
            if op.type != capstone.CS_OP_MEM:
                continue
            if op.mem.base == x86.X86_REG_RSP:
                at = rsp_at + op.mem.disp
            elif op.mem.base == x86.X86_REG_RBP:
                at = rbp_at + op.mem.disp
            else:
                continue
            if at < STACK_ARGUMENTS:
                continue
            if i.mnemonic == 'mov' and n == 0:
                written.update(range(at, at + op.size))
                reach = max(reach, at + op.size)
            elif i.mnemonic == 'lea' and at in written:
                continue
            else:
                raise SystemExit(f'pass+{i.address - begin:#x}: `{i.mnemonic} {i.op_str}` reads its caller frame')
    return reach - 8


def search_return_slot(begin, ins):
    """How far above the return address of the search's builder calls its own return address lies, from its decoded
    prologue: home-area stores (rsp unmoved), pushes, `mov rbp, rsp`, `sub rsp, X`, and nothing else moving rsp before
    the second builder call. The filler's relay reads the search's return address there (strike_target_lists_relay.S);
    any other frame refuses here, and the search's hash refuses it at install."""
    k = 0
    while ins[k].mnemonic == 'mov' and ins[k].operands[0].type == capstone.CS_OP_MEM and \
            ins[k].operands[0].mem.base == x86.X86_REG_RSP and 8 <= ins[k].operands[0].mem.disp < STACK_ARGUMENTS:
        k += 1
    pushes = 0
    while ins[k].mnemonic == 'push':
        pushes += 1
        k += 1
    if f'{ins[k].mnemonic} {ins[k].op_str}' != 'mov rbp, rsp' or ins[k + 1].mnemonic != 'sub' or \
            ins[k + 1].operands[0].reg != x86.X86_REG_RSP or ins[k + 1].operands[1].type != capstone.CS_OP_IMM:
        raise SystemExit(f'search+{ins[k].address - begin:#x}: not the reviewed frame setup')
    frame = ins[k + 1].operands[1].imm
    for i in ins[k + 2:]:
        if i.address - begin > SEARCH_CALL_B:
            break
        if i.mnemonic != 'call' and x86.X86_REG_RSP in i.regs_access()[1]:
            raise SystemExit(f'search+{i.address - begin:#x}: rsp moves before the builder calls')
    # At a builder call rsp is the frame's bottom; the call's return address sits 8 below it, the search's own return
    # address above the frame and the pushes.
    return 8 + frame + 8 * pushes


def vector_uses(begin, ins):
    """The search's uses of its two vectors (rbp - 0x38 to rbp - 0x8), by (offset from rbp, access). After its prologue
    rbp = rsp + 0x80, so an rsp-based operand landing there counts too, as an unreviewed use."""
    uses, body = {}, False
    for i in ins:
        if not body:
            body = i.mnemonic == 'sub' and i.operands[0].reg == x86.X86_REG_RSP
            continue
        for k, op in enumerate(i.operands):
            if op.type != capstone.CS_OP_MEM or op.mem.index:
                continue
            if op.mem.base == x86.X86_REG_RBP:
                d = op.mem.disp
            elif op.mem.base == x86.X86_REG_RSP:
                d = op.mem.disp - 0x80
                if VECTOR_B <= d < VECTOR_A + 0x18:
                    raise SystemExit(f'search+{i.address - begin:#x}: `{i.mnemonic} {i.op_str}` reaches a vector from rsp')
                continue
            else:
                continue
            if not VECTOR_B <= d < VECTOR_A + 0x18:
                continue
            if i.mnemonic == 'lea':
                access = 'address'
            elif i.mnemonic == 'mov' and k == 0 and len(i.operands) == 2:
                access = 'write'
            elif i.mnemonic in ('mov', 'movsxd') and k == 1:
                access = 'read'
            else:
                raise SystemExit(f'search+{i.address - begin:#x}: `{i.mnemonic} {i.op_str}` uses a vector unreviewed')
            uses[(d, access)] = uses.get((d, access), 0) + 1
    return uses


def fh4(binary, routine):
    """The routine's __CxxFrameHandler4 unwind map [(action, object offset, next)] and ip-to-state rows [(ip, state)]."""
    def u8(rva):
        return binary.read(rva, 1)[0]

    def u32(rva):
        return struct.unpack('<I', binary.read(rva, 4))[0]

    def compressed(rva):
        first = u8(rva)
        if first & 1 == 0:
            return first >> 1, 1
        if first & 3 == 1:
            return struct.unpack('<H', binary.read(rva, 2))[0] >> 2, 2
        if first & 7 == 3:
            return int.from_bytes(binary.read(rva, 3), 'little') >> 3, 3
        if first & 15 == 7:
            return u32(rva) >> 4, 4
        return u32(rva + 1), 5

    entry = next(e for e in binary.pe.DIRECTORY_ENTRY_EXCEPTION if e.struct.BeginAddress == routine)
    info = entry.struct.UnwindData if hasattr(entry.struct, 'UnwindData') else entry.struct.UnwindInfoAddress
    flags, codes, frame = u8(info) >> 3, u8(info + 2), u8(info + 3)
    if flags != 2 or frame != 0:
        raise SystemExit(f'{routine:#x}: unwind flags {flags}, frame {frame:#x} (a termination handler, rsp frame expected)')
    func_info = u32(info + 4 + 2 * (codes + (codes & 1)) + 4)
    if u8(func_info) != 0x28:
        raise SystemExit(f'{routine:#x}: FuncInfo4 header {u8(func_info):#x} (an unwind map and EH flags only expected)')
    unwind_map, ip_map = u32(func_info + 1), u32(func_info + 5)
    count, n = compressed(unwind_map)
    p, entries = unwind_map + n, []
    for _ in range(count):
        next_and_kind, n = compressed(p)
        p += n
        if next_and_kind & 3 != 1:
            raise SystemExit(f'{routine:#x}: an unwind action of kind {next_and_kind & 3} (frame object destructors expected)')
        action = u32(p)
        obj, n = compressed(p + 4)
        p += 4 + n
        entries.append((action, obj, next_and_kind >> 2))
    count, n = compressed(ip_map)
    p, rows, ip = ip_map + n, [], routine
    for _ in range(count):
        delta, n = compressed(p)
        state, m = compressed(p + n)
        p += n + m
        ip += delta
        rows.append((ip, state - 1))
    return entries, rows


def state_at(rows, ip):
    state = -1
    for at, s in rows:
        if at <= ip:
            state = s
    return state


def find_builders(binary, text_rva, text):
    found = {}
    for label, array in (('builder_a', ARRAY_A), ('builder_b', ARRAY_B)):
        needle = b'\x45\x8b\x88' + struct.pack('<I', array + 12)   # mov r9d, dword ptr [r8 + count]
        hits, k = set(), text.find(needle)
        while k >= 0:
            span = binary.enclosing(text_rva + k)
            if span:
                hits.add(span[0])
            k = text.find(needle, k + 1)
        if len(hits) != 1:
            raise SystemExit(f'{label}: {len(hits)} routines load [r8 + {array + 12:#x}] (expected 1)')
        found[label] = hits.pop()
    return found


def main_discovery(binary, dump=None):
    text_rva, text = text_section(binary)
    speed = speed_discovery(binary)
    manager = int(speed['manager']['rva'], 16)
    tables, names, inss, ends = {}, {}, {}, {}
    tables['manager'], names['manager'], _ = normalized(binary, manager, manager + speed['manager']['size'])
    pass_ = callee(tables['manager'], names['manager'], PASS_CALL, 'manager')
    if direct_callers(binary, text_rva, text, pass_) != [manager + PASS_CALL]:
        raise SystemExit('the pass has another direct caller')
    ends['pass_routine'] = routine_at(binary, pass_, 'pass')
    tables['pass_routine'], _, pins = reviewed(binary, pass_, ends['pass_routine'], 'pass_routine')
    area = stack_argument_area(pass_, pins)
    outgoing = [t for t in tables['manager'].values() if t.startswith('sub rsp, ')]
    if len(outgoing) != 1 or int(outgoing[0].split(', ')[1], 16) < area or area > PASS_OUTGOING_AREA:
        raise SystemExit(f'the pass writes {area:#x} bytes of the caller outgoing area; the manager reserves '
                         f'{outgoing}, the wrapper {PASS_OUTGOING_AREA:#x}')

    starts = find_builders(binary, text_rva, text)
    for label, begin in starts.items():
        ends[label] = routine_at(binary, begin, label)
        tables[label], names[label], inss[label] = reviewed(binary, begin, ends[label], label)
    for key in ('G0', 'G1', 'G2', 'E3'):
        if names['builder_a'].get(key) != names['builder_b'].get(key):
            raise SystemExit(f'the builders disagree on {key}')
    if len(callees(tables['builder_a'], names['builder_a'])) != 1 or len(callees(tables['builder_b'], names['builder_b'])) != 1:
        raise SystemExit('a builder makes more than its one call, the append')
    append = names['builder_a']['E3']

    callers_a = {binary.enclosing(s)[0] for s in direct_callers(binary, text_rva, text, starts['builder_a'])}
    callers_b = {binary.enclosing(s)[0] for s in direct_callers(binary, text_rva, text, starts['builder_b'])}
    if len(callers_a & callers_b) != 1:
        raise SystemExit(f'{len(callers_a & callers_b)} routines call both builders (expected 1)')
    search = (callers_a & callers_b).pop()
    ends['search'] = routine_at(binary, search, 'search')
    tables['search'], names['search'], inss['search'] = reviewed(binary, search, ends['search'], 'search')
    calls = [i.address - search for i in inss['search'] if i.mnemonic == 'call']
    if calls[:2] != [SEARCH_CALL_A, SEARCH_CALL_B] or \
            callee(tables['search'], names['search'], SEARCH_CALL_A, 'search') != starts['builder_a'] or \
            callee(tables['search'], names['search'], SEARCH_CALL_B, 'search') != starts['builder_b']:
        raise SystemExit('the search does not call builder a and builder b first, at the reviewed sites')
    slot = search_return_slot(search, inss['search'])
    if slot != SEARCH_RETURN_SLOT:
        raise SystemExit(f'the search\'s frame puts its return address {slot:#x} above its builder calls\' '
                         f'(reviewed {SEARCH_RETURN_SLOT:#x})')
    uses = vector_uses(search, inss['search'])
    if uses != REVIEWED_VECTOR_USES:
        raise SystemExit(f'the search\'s vector uses: {sorted(uses.items())}')
    entries, rows = fh4(binary, search)
    dtor = entries[0][0] if entries else None
    if [(e[0], e[1]) for e in entries] != [(dtor, 0x80 + VECTOR_A), (dtor, 0x80 + VECTOR_B)]:
        raise SystemExit(f'the search\'s unwind map: {entries}')
    if state_at(rows, search + SEARCH_CALL_A) != -1 or state_at(rows, search + SEARCH_CALL_B) != 0:
        raise SystemExit('builder a\'s call must destroy nothing and builder b\'s only vector a when they throw')
    ends['dtor'] = routine_at(binary, dtor, 'dtor')
    tables['dtor'], names['dtor'], _ = reviewed(binary, dtor, ends['dtor'], 'dtor')
    if names['dtor'].get('G0') != names['builder_a']['G0'] or len(callees(tables['dtor'], names['dtor'])) != 1:
        raise SystemExit('the vector destructor resets another vtable or makes another call')
    free_stub = names['dtor']['E1']
    others = [c for c in callees(tables['search'], names['search']) if c not in (starts['builder_a'], starts['builder_b'])]
    frees = [c for c in others if c == free_stub]
    distances = sorted(set(c for c in others if c != free_stub))
    if len(frees) != 3 or len(distances) != 1:
        raise SystemExit(f'the search\'s other calls: {[hex(c) for c in others]} (three frees and the distance expected)')
    distance = distances[0]
    ends['distance'] = routine_at(binary, distance, 'distance')
    tables['distance'], names['distance'], _ = reviewed(binary, distance, ends['distance'], 'distance')
    if callees(tables['distance'], names['distance']) or names['distance']:
        raise SystemExit('the distance calls or reads outside itself')

    candidates = []
    for site in direct_callers(binary, text_rva, text, search):
        begin = binary.enclosing(site)[0]
        lines, lnames, _ = normalized(binary, begin, binary.enclosing(begin)[1])
        if site - begin == SEARCH_CALL and all(lines.get(o) == t for w, o, t in REVIEWED_LINES if w == 'check'):
            candidates.append((begin, lines, lnames))
    if len(candidates) != 1:
        raise SystemExit(f'{len(candidates)} callers of the search have the target check\'s reviewed lines (expected 1)')
    check, tables['check'], names['check'] = candidates[0]
    ends['check'] = binary.enclosing(check)[1]
    reviewed(binary, check, ends['check'], 'check')
    if CHECK_RETURN not in tables['check']:
        raise SystemExit('the search\'s return address is not an instruction of the target check')
    if (names['check']['G3'], names['check']['G4']) != (names['builder_a']['G1'], names['builder_a']['G2']):
        raise SystemExit('the target check looks the owner\'s fleet up in another table than the builders\' fleets')

    for owner, offset, expected in REVIEWED_LINES:
        got = tables[owner].get(offset)
        if got != expected:
            raise SystemExit(f'{owner}+{offset:#x}: reviewed `{expected}`, found `{got}`')

    loops = sorted(direct_callers(binary, text_rva, text, check))
    if len(loops) != 2:
        raise SystemExit(f'the target check has {len(loops)} direct callers (expected the pass\'s two loops)')
    loop_records = []
    for site in loops:
        begin, end = binary.enclosing(site)
        lines, lnames, _ = normalized(binary, begin, end)
        last = lines.get(site - begin - 0x7, '')
        craft = last[len('lea rcx, ['):].split(' ')[0] if last.startswith('lea rcx, [') else None
        if craft not in ('rdi', 'rsi'):
            raise SystemExit(f'loop {site:#x}: `{last}` does not pass a craft register')
        for delta, template in REVIEWED_LOOP_LINES:
            expected = template.format(c=craft)
            if lines.get(site - begin + delta) != expected:
                raise SystemExit(f'loop {site:#x}{delta:+#x}: reviewed `{expected}`, found `{lines.get(site - begin + delta)}`')
        used = set(lnames.values())
        for key in ('craft_table_global', 'null_craft_global', 'ship_table_global', 'null_ship_global'):
            if int(speed[key], 16) not in used:
                raise SystemExit(f'loop {site:#x}: does not read {key}')
        loop_records.append(dict(site=hex(site), craft_register=craft, routine=dict(rva=hex(begin), size=end - begin)))

    ends['append'] = extent(binary, append)
    tables['append'], names['append'], ains = reviewed(binary, append, ends['append'], 'append')
    stubs = [c for c in callees(tables['append'], names['append']) if binary.read(c, 1) == b'\xe9']
    if len(stubs) != 1:
        raise SystemExit(f'the append calls {len(stubs)} jump stubs (operator new expected)')
    new_stub = stubs[0]
    new = jump_stub(binary, new_stub, 'new stub')
    ends['new'] = routine_at(binary, new, 'operator new')
    tables['new'], _, _ = reviewed(binary, new, ends['new'], 'new')
    factor = [rip_target(i) for i in ains if i.mnemonic == 'mulss']
    if len(factor) != 1:
        raise SystemExit('the append has no single growth factor')
    # The append frees an outgrown buffer through the vector's vtable, slot 3: the deallocate, which frees through the
    # free stub. Its other calls copy (four times) and rotate the inserted ids into place.
    vtable = names['builder_a']['G0']
    deallocate = struct.unpack('<Q', binary.read(vtable + 8 * DEALLOCATE_SLOT, 8))[0] - binary.pe.OPTIONAL_HEADER.ImageBase
    ends['deallocate'] = routine_at(binary, deallocate, 'deallocate')
    tables['deallocate'], names['deallocate'], _ = reviewed(binary, deallocate, ends['deallocate'], 'deallocate')
    if callees(tables['deallocate'], names['deallocate']) != [free_stub]:
        raise SystemExit('the vector\'s deallocate does not free through the free stub alone')
    if [t for t in tables['append'].values() if t.startswith('call qword ptr [')] != [f'call qword ptr [rax + {8 * DEALLOCATE_SLOT:#x}]']:
        raise SystemExit('the append does not free an outgrown buffer through the vtable\'s deallocate alone')
    appended = callees(tables['append'], names['append'])
    if len(appended) != 6 or appended[0] != new_stub or len(set(appended[1:5])) != 1 or appended[5] in (new_stub, appended[1]):
        raise SystemExit(f'the append\'s calls: {[hex(c) for c in appended]} (operator new, four copies, the rotate)')
    copy, rotate = appended[1], appended[5]
    ends['rotate'] = routine_at(binary, rotate, 'rotate')
    tables['rotate'], names['rotate'], _ = reviewed(binary, rotate, ends['rotate'], 'rotate')
    if names['rotate'] or ends['rotate'] == binary.enclosing(rotate)[1]:
        raise SystemExit('the rotate reads or calls outside itself, or lacks its chained parts')
    if dump is not None:
        for label in SHAPES:
            dump.write(f'== {label} {shape(tables[label])}\n')
            for k in sorted(tables[label]):
                dump.write(f'  +{k:#x}: {tables[label][k]}\n')
            dump.write(f'  names {dict((n, hex(a)) for n, a in names.get(label, {}).items())}\n')

    span = lambda label, begin: describe(binary, begin, ends[label] - begin)   # noqa: E731
    return dict(
        manager=speed['manager'], pass_routine=span('pass_routine', pass_), pass_call=hex(manager + PASS_CALL),
        pass_outgoing_area=area,
        check=span('check', check), search_call=hex(check + SEARCH_CALL), check_return=hex(check + CHECK_RETURN),
        search=span('search', search), search_call_a=hex(search + SEARCH_CALL_A), search_call_b=hex(search + SEARCH_CALL_B),
        builder_a=span('builder_a', starts['builder_a']), builder_b=span('builder_b', starts['builder_b']),
        append=span('append', append), growth_factor=hex(factor[0]), new_stub=hex(new_stub), new=span('new', new),
        dtor=span('dtor', dtor), free_stub=hex(free_stub), free=hex(jump_stub(binary, free_stub, 'free stub')),
        distance=span('distance', distance), deallocate=span('deallocate', deallocate), copy=hex(copy),
        rotate=span('rotate', rotate), search_return_slot=SEARCH_RETURN_SLOT,
        vector_vtable=hex(names['builder_a']['G0']), fleet_table_global=hex(names['builder_a']['G1']),
        default_fleet_global=hex(names['builder_a']['G2']),
        craft_table_global=speed['craft_table_global'], null_craft_global=speed['null_craft_global'],
        ship_table_global=speed['ship_table_global'], null_ship_global=speed['null_ship_global'],
        loops=loop_records, shape={k: shape(tables[k]) for k in SHAPES})


KIND_CODES = dict(call=0, jump=1, rip=2, gs=3)
# The routines the model-world test runs at their own RVAs (tests/strike_target_lists_test.cpp).
FIXTURE_ROUTINES = ('manager', 'pass_routine', 'check', 'search', 'builder_a', 'builder_b', 'new', 'dtor', 'append', 'deallocate',
                    'distance', 'rotate')
REVIEWED_KEYS = ('pass_call', 'search_call', 'check_return', 'search_return_slot',
                 'pass_outgoing_area', 'search_call_a', 'search_call_b', 'growth_factor', 'new_stub', 'free_stub', 'free',
                 'copy', 'vector_vtable', 'fleet_table_global', 'default_fleet_global', 'craft_table_global', 'null_craft_global', 'ship_table_global',
                 'null_ship_global', 'loops', 'shape')
NOTE = ('Second mask word, bit 11. The strike craft manager (MANAGER) calls the pass at PASS_CALL; the target check '
        '(CHECK) calls the target search (SEARCH), which builds two candidate lists from the craft owner\'s fleet (for every '
        'fleet in its combat list, one of that fleet\'s two id arrays) with BUILDER_A and BUILDER_B at its first two calls. '
        'The pass call goes to a wrapper that builds both lists of every fleet the pass\'s crafts will search with the '
        'engine\'s builders, publishes them for the pass and destroys them after it; the builder calls go to a filler '
        'that gives a search the target check made one engine operator new allocation holding the built list. Checked '
        'passes (the first 64, then one in 64) compare every list with the engine\'s builder; a difference turns the '
        'feature off. Off by default until its first bench. Proof: tests/strike_target_lists_test.cpp, discovery: '
        'tools/strike_target_lists.py.')


def write_manifest(binary, manifest_path):
    raw = manifest_path.read_bytes().decode('utf-8')
    manifest = json.loads(raw)
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    found = main_discovery(binary)
    manifest['strike_target_lists'] = found
    note = NOTE
    for key, value in (('(MANAGER)', f'({found["manager"]["rva"]})'), ('PASS_CALL', found['pass_call']),
                       ('(CHECK)', f'({found["check"]["rva"]})'), ('(SEARCH)', f'({found["search"]["rva"]})'),
                       ('BUILDER_A', found['builder_a']['rva']), ('BUILDER_B', found['builder_b']['rva'])):
        note = note.replace(key, value)
    manifest['features']['strike_target_lists'] = dict(bit=2**11, word=2, state='standalone passed', note=note)
    text = json.dumps(manifest, indent=2) + '\n'
    if '\r\n' in raw:
        text = text.replace('\n', '\r\n')    # a CRLF manifest stays CRLF, so no other line changes
    manifest_path.write_bytes(text.encode('utf-8'))
    print(f'{manifest_path}: strike_target_lists written (pass call {found["pass_call"]}, search {found["search"]["rva"]})')


def fixture(binary, manifest_path, output):
    """strike_target_lists.bin: b'SMTSTL01'; the routine count; per routine (FIXTURE_ROUTINES, in order): rva, size, bytes,
    the external count, then per external its kind (0 call, 1 jump, 2 rip, 3 gs), offset and target; then the growth
    factor's rva and its four bytes."""
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    stored = manifest['strike_target_lists']
    found = main_discovery(binary)
    for key in REVIEWED_KEYS + FIXTURE_ROUTINES:
        if stored[key] != found[key]:
            raise SystemExit(f'strike_target_lists.{key}: the reviewed manifest says {stored[key]}, the code {found[key]}')
    data = bytearray(b'SMTSTL01' + struct.pack('<I', len(FIXTURE_ROUTINES)))
    for name in FIXTURE_ROUTINES:
        r = stored[name]
        rva, size = int(r['rva'], 16), r['size']
        data += struct.pack('<QI', rva, size) + binary.read(rva, size) + struct.pack('<I', len(r['externals']))
        for e in r['externals']:
            data += struct.pack('<IIQ', KIND_CODES[e['kind']], int(e['offset'], 16), int(e['target'], 16))
    factor = int(stored['growth_factor'], 16)
    data += struct.pack('<Q', factor) + binary.read(factor, 4)
    output.mkdir(parents=True, exist_ok=True)
    (output / 'strike_target_lists.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='strike_target_lists.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'strike_target_lists_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8',
                                                             newline='\n')
    print('Wrote strike_target_lists.bin; game was not launched')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', required=True)
    parser.add_argument('--expected-sha256')
    parser.add_argument('--fixture', type=Path)
    parser.add_argument('--manifest', type=Path)
    parser.add_argument('--write', action='store_true')
    parser.add_argument('--output', type=Path)
    parser.add_argument('--dump', type=Path, help='with a discovery report: every routine\'s normalized lines')
    args = parser.parse_args()
    expected = args.expected_sha256
    source = args.fixture or args.manifest
    if source:
        expected = json.loads(source.read_text(encoding='utf-8'))['executable']['sha256']
    if not expected:
        parser.error('supply --expected-sha256, --manifest or --fixture')
    try:
        binary = Binary(args.exe, expected_sha256=expected)
    except ValueError as error:
        raise SystemExit(str(error))
    if args.fixture:
        if not args.output:
            parser.error('--fixture needs --output')
        fixture(binary, args.fixture, args.output)
        return
    if args.manifest and args.write:
        write_manifest(binary, args.manifest)
        return
    if not args.output:
        parser.error('--output is required for a discovery report')
    dump = args.dump.open('w', encoding='utf-8', newline='\n') if args.dump else None
    result = main_discovery(binary, dump)
    if dump:
        dump.close()
    report = dict(executable_sha256=binary.sha256, game_launched=False, status='discovery report, not a manifest',
                  strike_target_lists=result)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'search {result["search"]["rva"]}, check {result["check"]["rva"]}, pass call {result["pass_call"]}, '
          f'builders {result["builder_a"]["rva"]} {result["builder_b"]["rva"]}, pass outgoing area '
          f'{result["pass_outgoing_area"]:#x}; wrote {args.output}')


if __name__ == '__main__':
    main()
