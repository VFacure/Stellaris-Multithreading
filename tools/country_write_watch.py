"""Check the country write watch's section of one reviewed build against the executable (Caspar, second-word feature
country_write_watch). Static only; never runs the game.

    python tools/country_write_watch.py --manifest research/builds/<id>/manifest.json --exe <stellaris.exe>
                                        [--output research/private/<id>/country_write_watch_verification.json]
    python tools/country_write_watch.py ... --describe    print each routine's size and hash, for a reviewer

The feature hooks each candidate (a subtree of the country daily update) and, while one call runs, protects every
other country object and the watched globals (src/country_write_watch.hpp). This tool checks, from the instructions,
the facts the DLL relies on:

daily update
- it keeps its country in rdi from its second block to its epilogue.

each candidate
- the executable holds exactly one direct call or jump to it, at `call_site_rva`, inside the daily update;
- that call passes `rdi + country_offset` in rcx, so the hook finds the country from the first argument;
- the instruction after the call does not read rax or xmm0, so the daily update uses no result;
- the candidate reads no stack argument and no xmm argument, so the hook's four integer arguments carry every one.

country class
- the deleting destructor calls the destructor, then frees `country_size` bytes with the sized delete;
- the destructor stores `country_vtable_rva` into the object, and that table's first slot is the deleting destructor;
- the destructor takes the address of a member at every candidate's non-zero `country_offset`, so the class the
  size belongs to is the one the daily update works on;
- `country_size` is above every offset the daily update uses, and the executable multiplies by it (countries sit in
  arrays with that stride).

globals
- every watched global lies in a writable section.

owned lists (C-104; src/country_owned.hpp), for each list
- the deleting destructor frees `object_size` bytes with the sized delete, and is the first slot of `vtable_rva`;
- the candidate reads the list's pointer at `list_offset` and its int32 count at `count_offset` of its argument;
- a list of ids: the candidate loads the registry global, masks the id with `index_mask`, compares the index with the
  registry's count, loads the entry array, takes the object at the entry's object offset (stride 16) and compares the
  object's id field with the id.

thread scratch pool (C-104), the executable's thread_local
- the initializer reads the TLS array (gs:[0x58]) at slot 0, adds `tls_slot_offset`, allocates `pool_size` bytes with
  operator new, stores a vector table at every 0x18 bytes of the pool, and stores the pool into the slot;
- the acquire tests the on-demand guard byte at `tls_guard_offset`, reads the slot, takes the last buffer of the first
  vector (count at +0x14, data at +8) or allocates a `buffer_size`-byte buffer with the `buffer_vtable_rva` table, and
  lowers the count;
- the release compares the count with the capacity (+0x10), stores the buffer at data[count] and raises the count;
- the user (the scratch site the sitting saw, under diplomacy) reads the slot through the TLS array, calls the acquire
  and the release, and stores `element_size`-byte elements into a buffer.

Exit code 0 when every fact holds, 1 with the first fact that does not.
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

WRITABLE = 0x80000000
RAX = (x86.X86_REG_RAX, x86.X86_REG_EAX, x86.X86_REG_AX, x86.X86_REG_AL, x86.X86_REG_AH, x86.X86_REG_XMM0)
XMM_ARGUMENTS = (x86.X86_REG_XMM0, x86.X86_REG_XMM1, x86.X86_REG_XMM2, x86.X86_REG_XMM3)
RDI = (x86.X86_REG_RDI, x86.X86_REG_EDI, x86.X86_REG_DI, x86.X86_REG_DIL)
SHADOW = 0x28   # return address and four home slots: the first stack argument lies this far above the entry rsp


class Refused(Exception):
    pass


def require(condition, what):
    if not condition:
        raise Refused(what)


def text(ins):
    return f'{ins.mnemonic} {ins.op_str}'.strip()


def decode(binary, name, routine):
    """The routine's instructions. A routine may end with a jump table: 4-byte RVAs of its own code, after a `ret`,
    `jmp` or `int3` and any alignment padding. The table is data and is not decoded; everything before it must decode
    exactly."""
    rva, size = int(routine['rva'], 16), routine['size']
    code = binary.read(rva, size)
    instructions = list(binary.cs.disasm(code, rva))
    end = rva + size
    own = lambda at: all(rva <= struct.unpack_from('<I', code, k - rva)[0] < end for k in range(at, end, 4))
    table = end
    for k, ins in enumerate(instructions):
        if ins.mnemonic not in ('ret', 'jmp', 'int3'):
            continue
        # Alignment padding may stand between the closing instruction and the table.
        last = k
        while last + 1 < len(instructions) and instructions[last + 1].mnemonic in ('nop', 'int3'):
            last += 1
        after = instructions[last].address + instructions[last].size
        if after < end and (end - after) % 4 == 0 and own(after):
            table = after
            instructions = instructions[:last + 1]
            break
    decoded = instructions[-1].address + instructions[-1].size if instructions else rva
    require(decoded == table, f'{name} decodes to its full size, or to its jump table ({decoded:#x} of {end:#x})')
    return hashlib.sha256(code).hexdigest(), instructions


def direct_references(binary, target):
    """Every decoded direct call or jump to `target` in the executable's code."""
    found = []
    for ref in binary.address_refs(target):
        if ref['kind'] != 'branch_candidate':
            continue
        rva = int(ref['rva'], 16)
        ins = next(binary.cs.disasm(binary.read(rva, 5), rva), None)
        if ins and ins.size == 5 and ins.operands and ins.operands[0].type == capstone.CS_OP_IMM and ins.operands[0].imm == target:
            found.append(rva)
    return found


def check_daily(instructions):
    holder = next((k for k, i in enumerate(instructions[:16]) if text(i) == 'mov rdi, rcx'), None)
    require(holder is not None, 'the daily update copies its country into rdi')
    for ins in instructions[holder + 1:]:
        ops = ins.operands
        written = ops and ops[0].type == capstone.CS_OP_REG and ops[0].reg in RDI and \
            ins.mnemonic not in ('cmp', 'test', 'push', 'pop')
        require(not written, f'rdi holds the country for the whole daily update (rewritten at {ins.address:#x})')
    return dict(country_register='rdi', set_at=hex(instructions[holder].address))


def clears(ins):
    """`xor x, x`, `xorps x, x` and `pxor x, x` set the register to zero: a write, whatever capstone lists as read."""
    return ins.mnemonic in ('xor', 'xorps', 'xorpd', 'pxor') and len(ins.operands) == 2 and \
        all(o.type == capstone.CS_OP_REG for o in ins.operands) and ins.operands[0].reg == ins.operands[1].reg


def check_site(daily, candidate):
    """The call at call_site_rva passes rdi + country_offset in rcx, and its result is not used."""
    site = int(candidate['call_site_rva'], 16)
    offset = int(candidate['country_offset'], 16)
    at = {i.address: k for k, i in enumerate(daily)}
    require(site in at, f'{candidate["name"]}: the call site is an instruction of the daily update')
    k = at[site]
    call = daily[k]
    require(call.mnemonic == 'call' and call.operands[0].type == capstone.CS_OP_IMM and
            call.operands[0].imm == int(candidate['rva'], 16), f'{candidate["name"]}: the call site calls the candidate')
    made = f'lea {{}}, [rdi + {offset:#x}]' if offset else None
    before = [text(i) for i in daily[k - 2:k]]
    if offset:
        direct = made.format('rcx') == before[-1]
        through = len(before) == 2 and before[-1].startswith('mov rcx, ') and made.format(before[-1][9:]) == before[0]
        require(direct or through, f'{candidate["name"]}: rcx is rdi + {offset:#x} at the call ({before})')
    else:
        require(before[-1] == 'mov rcx, rdi', f'{candidate["name"]}: rcx is rdi at the call ({before})')
    after = daily[k + 1]
    read, _ = after.regs_access()
    require(clears(after) or not any(r in RAX for r in read),
            f'{candidate["name"]}: the daily update does not use a result ({text(after)})')
    return dict(site=hex(site), argument=before[-1], next=text(after))


def check_arguments(name, instructions):
    """No stack argument and no xmm argument is read: four integer registers carry everything."""
    pushes = subtracted = 0
    frame = None         # rbp = entry rsp - frame, when rbp is a frame pointer
    body = 0
    for k, ins in enumerate(instructions[:20]):
        t = text(ins)
        if ins.mnemonic == 'push':
            require(not subtracted, f'{name}: pushes come before the stack is lowered')
            pushes += 1
        elif t.startswith('sub rsp, 0x') or re.fullmatch(r'sub rsp, \d+', t):
            subtracted = ins.operands[1].imm
            body = k + 1
        elif t.startswith('lea rbp, [rsp'):
            # rbp = (entry - 8*pushes - what was subtracted so far) + disp
            frame = 8 * pushes + subtracted - ins.operands[1].mem.disp
            body = k + 1
        elif ins.mnemonic == 'mov' and ins.operands[0].type == capstone.CS_OP_MEM and ins.operands[0].mem.base == x86.X86_REG_RSP \
                and not pushes and ins.operands[0].mem.disp in (8, 0x10, 0x18, 0x20):
            continue     # an argument or a saved register stored in a home slot
        elif pushes and subtracted:
            break
    require(pushes and subtracted, f'{name}: the prologue pushes registers and lowers the stack by a constant')
    # A later `sub rsp, <register>` (alloca) moves rsp; from there only rbp-relative offsets are known.
    moved = next((k for k, i in enumerate(instructions) if i.mnemonic == 'sub' and i.operands[0].type == capstone.CS_OP_REG
                  and i.operands[0].reg == x86.X86_REG_RSP and i.operands[1].type == capstone.CS_OP_REG), len(instructions))
    require(moved == len(instructions) or frame is not None, f'{name}: a routine that moves rsp keeps a frame pointer')
    for k, ins in enumerate(instructions[body:], body):
        for op in ins.operands:
            if op.type != capstone.CS_OP_MEM:
                continue
            if op.mem.base == x86.X86_REG_RSP and k < moved and op.mem.index == 0:
                require(op.mem.disp < 8 * pushes + subtracted + SHADOW,
                        f'{name}: reads no stack argument ({text(ins)} at {ins.address:#x})')
            if op.mem.base == x86.X86_REG_RBP and frame is not None and op.mem.index == 0:
                require(op.mem.disp < frame + SHADOW, f'{name}: reads no stack argument ({text(ins)} at {ins.address:#x})')
    written = set()
    for ins in instructions:
        read, wrote = ins.regs_access()
        if not clears(ins):
            require(not any(r in XMM_ARGUMENTS and r not in written for r in read),
                    f'{name}: reads no xmm argument ({text(ins)} at {ins.address:#x})')
        written.update(r for r in wrote if r in XMM_ARGUMENTS)
        if clears(ins):
            written.add(ins.operands[0].reg)
        if ins.mnemonic in ('call', 'ret') or ins.mnemonic.startswith('j'):
            break    # past the first block every volatile register is the routine's own
    return dict(pushes=pushes, lowered=hex(subtracted), frame=None if frame is None else hex(frame))


def check_class(binary, section, destructor_instructions):
    size = int(section['country_size'], 16)
    vtable = int(section['country_vtable_rva'], 16)
    evidence = section['evidence']
    sized_delete = int(evidence['sized_delete_rva'], 16)
    destructor = int(evidence['destructor_rva'], 16)
    texts = [text(i) for i in destructor_instructions]
    calls = [(k, i.operands[0].imm) for k, i in enumerate(destructor_instructions)
             if i.mnemonic == 'call' and i.operands[0].type == capstone.CS_OP_IMM]
    require([target for _, target in calls] == [destructor, sized_delete],
            'the deleting destructor calls the destructor, then the sized delete')
    holder = next((t.split(',')[0][4:] for t in texts[:8] if re.fullmatch(r'mov r\w+, rcx', t)), None)
    require(holder is not None, 'the deleting destructor keeps `this` in a register')
    k = calls[1][0]
    require(texts[k - 2] == f'mov edx, {size:#x}' and texts[k - 1] == f'mov rcx, {holder}',
            f'the sized delete frees country_size bytes of `this` ({texts[k - 2:k]})')
    span = binary.enclosing(destructor)
    require(span and span[0] == destructor, 'the destructor starts a routine')
    body = list(binary.cs.disasm(binary.read(span[0], span[1] - span[0]), span[0]))
    stores = [(k, i) for k, i in enumerate(body[:24]) if text(i) == 'mov qword ptr [rcx], rax']
    require(stores, 'the destructor stores a table into the object')
    load = body[stores[0][0] - 1]
    require(load.mnemonic == 'lea' and load.operands[1].mem.base == x86.X86_REG_RIP and
            load.address + load.size + load.operands[1].mem.disp == vtable, 'the destructor stores country_vtable_rva into the object')
    slot = struct.unpack('<Q', binary.read(vtable, 8))[0] - binary.pe.OPTIONAL_HEADER.ImageBase
    require(slot == int(section['deleting_destructor']['rva'], 16), "the table's first slot is the deleting destructor")
    members = {i.operands[1].mem.disp for i in body if i.mnemonic == 'lea' and i.operands[1].type == capstone.CS_OP_MEM
               and i.operands[1].mem.base not in (x86.X86_REG_RIP, x86.X86_REG_RSP, x86.X86_REG_RBP)}
    for candidate in section['candidates']:
        offset = int(candidate['country_offset'], 16)
        require(not offset or offset in members, f'the destructor names the member at {offset:#x} ({candidate["name"]})')
    return dict(destructor=hex(destructor), this_register=holder, size=hex(size), members_checked=len(section['candidates']))


def check_size(binary, section, daily):
    size = int(section['country_size'], 16)
    highest = max((op.mem.disp for i in daily for op in i.operands
                   if op.type == capstone.CS_OP_MEM and op.mem.base == x86.X86_REG_RDI), default=0)
    require(highest < size, f'country_size is above every offset the daily update uses ({highest:#x})')
    code = next(s for s in binary.pe.sections if s.Name.startswith(b'.text'))
    data = code.get_data()
    strides = []
    for m in re.finditer(re.escape(struct.pack('<I', size)), data):
        start = m.start() - 3
        ins = next(binary.cs.disasm(data[start:start + 7], code.VirtualAddress + start), None)
        if ins and ins.mnemonic == 'imul' and ins.size == 7:
            strides.append(ins.address)
    require(strides, 'the executable multiplies an index by country_size')
    return dict(highest_offset=hex(highest), stride_sites=[hex(s) for s in strides[:8]])


def check_globals(binary, section):
    for g in section['globals']:
        rva, size = int(g['rva'], 16), 8 if g['pointer'] else int(g['size'], 16)
        home = next((s for s in binary.pe.sections if s.VirtualAddress <= rva and rva + size <= s.VirtualAddress + s.Misc_VirtualSize), None)
        require(home is not None and home.Characteristics & WRITABLE, f'global {g["name"]} lies in a writable section')
    return dict(count=len(section['globals']))


def checked(binary, name, routine):
    digest, instructions = decode(binary, name, routine)
    require(digest == routine['sha256'], f'{name}: the executable holds different bytes')
    return instructions


def rip_target(ins):
    mem = next((o.mem for o in ins.operands if o.type == capstone.CS_OP_MEM and o.mem.base == x86.X86_REG_RIP), None)
    return None if mem is None else ins.address + ins.size + mem.disp


def number(value):
    """A number as capstone spells it in an operand: below ten in decimal, otherwise in hex."""
    return str(value) if value < 10 else hex(value)


def has(texts, pattern, what):
    require(any(re.fullmatch(pattern, t) for t in texts), what)


def check_owned_list(binary, section, owned, candidate_code):
    name = owned['name']
    size, vtable = int(owned['object_size'], 16), int(owned['vtable_rva'], 16)
    sized_delete = int(section['evidence']['sized_delete_rva'], 16)
    deleting = checked(binary, f'{name}.deleting_destructor', owned['deleting_destructor'])
    texts = [text(i) for i in deleting]
    frees = [k for k, i in enumerate(deleting) if i.mnemonic == 'call' and i.operands[0].type == capstone.CS_OP_IMM
             and i.operands[0].imm == sized_delete]
    require(len(frees) == 1 and f'mov edx, {size:#x}' in texts[max(0, frees[0] - 3):frees[0]],
            f'{name}: the deleting destructor frees object_size bytes')
    slot = struct.unpack('<Q', binary.read(vtable, 8))[0] - binary.pe.OPTIONAL_HEADER.ImageBase
    require(slot == int(owned['deleting_destructor']['rva'], 16), f'{name}: the first slot of vtable_rva is the deleting destructor')
    code = candidate_code[owned['candidate']]
    holder = next((text(i).split(',')[0][4:] for i in code[:16] if re.fullmatch(r'mov r\w+, rcx', text(i))), None)
    require(holder is not None, f'{name}: the candidate keeps its argument in a register')
    texts = [text(i) for i in code]
    lo, co = int(owned['list_offset'], 16), int(owned['count_offset'], 16)
    has(texts, rf'mov r\w+, qword ptr \[{holder} \+ {lo:#x}\]', f'{name}: the candidate reads the list at {lo:#x}')
    has(texts, rf'(mov|movsxd) r\w+, dword ptr \[{holder} \+ {co:#x}\]', f'{name}: the candidate reads the count at {co:#x}')
    fact = dict(object_size=hex(size), vtable=hex(vtable), argument_register=holder)
    registry = owned.get('registry')
    if registry is None:
        return fact
    glob = int(registry['global_rva'], 16)
    require(int(registry['entry_stride'], 16) == 16, f'{name}: the tool reads a registry of 16-byte entries only')
    wanted = [rf'and eax, {int(registry["index_mask"], 16):#x}',
              None,   # the count compare, against the register the global was loaded into
              None,   # the entry array, the same
              r'add rcx, rcx',
              rf'mov r\w+, qword ptr \[rax \+ rcx\*8 \+ {number(int(registry["entry_object_offset"], 16))}\]',
              rf'cmp dword ptr \[r\w+ \+ {number(int(registry["object_id_offset"], 16))}\], e\w+']
    sites = []
    for k, ins in enumerate(code):
        if ins.mnemonic != 'mov' or rip_target(ins) != glob:
            continue
        reg = text(ins).split(',')[0][4:]
        wanted[1] = rf'cmp eax, dword ptr \[{reg} \+ {int(registry["count_offset"], 16):#x}\]'
        wanted[2] = rf'mov rax, qword ptr \[{reg} \+ {int(registry["entries_offset"], 16):#x}\]'
        window = texts[k + 1:k + 16]
        if all(any(re.fullmatch(w, t) for t in window) for w in wanted):
            sites.append(hex(ins.address))
    require(sites, f'{name}: the candidate looks its ids up in the registry at {glob:#x} as the manifest says')
    return dict(fact, registry_lookups=sites)


def check_thread_scratch(binary, scratch, operator_new):
    slot, guard = int(scratch['tls_slot_offset'], 16), int(scratch['tls_guard_offset'], 16)
    pool, buffer_size = int(scratch['pool_size'], 16), int(scratch['buffer_size'], 16)
    element = int(scratch['element_size'], 16)
    init = checked(binary, 'thread_scratch.initializer', scratch['initializer'])
    texts = [text(i) for i in init]
    for wanted in [r'mov rax, qword ptr gs:\[0x58\]', rf'mov e\w+, {slot:#x}', r'add r\w+, qword ptr \[rax\]',
                   rf'mov ecx, {pool:#x}', r'mov qword ptr \[r\w\w\], rax']:
        has(texts, wanted, f'thread_scratch.initializer: {wanted}')
    calls = [i.operands[0].imm for i in init if i.mnemonic == 'call' and i.operands[0].type == capstone.CS_OP_IMM]
    require(calls == [operator_new], 'thread_scratch.initializer: its one call is operator new')
    for vector in range(0, pool, 0x18):
        at = r'\[rax\]' if not vector else rf'\[rax \+ {vector:#x}\]'
        has(texts, rf'mov qword ptr {at}, rcx', f'thread_scratch.initializer: a vector table at pool+{vector:#x}')
    acquire = checked(binary, 'thread_scratch.acquire', scratch['acquire'])
    texts = [text(i) for i in acquire]
    for wanted in [r'mov rax, qword ptr gs:\[0x58\]', rf'mov ebp, {guard:#x}', r'cmp byte ptr \[rsi \+ rbp\], 0',
                   rf'mov r14d, {slot:#x}', r'mov rax, qword ptr \[r14 \+ rsi\]', r'cmp dword ptr \[rax \+ 0x14\], 0',
                   rf'mov ecx, {buffer_size:#x}', r'mov rdi, qword ptr \[rax \+ rcx\*8 - 8\]', r'mov dword ptr \[rcx \+ 0x14\], eax']:
        has(texts, wanted, f'thread_scratch.acquire: {wanted}')
    tables = [rip_target(i) for k, i in enumerate(acquire[:-1]) if i.mnemonic == 'lea' and text(acquire[k + 1]) == 'mov qword ptr [rdi], rax']
    require(tables == [int(scratch['buffer_vtable_rva'], 16)], f'thread_scratch.acquire: a new buffer gets buffer_vtable_rva')
    release = checked(binary, 'thread_scratch.release', scratch['release'])
    texts = [text(i) for i in release]
    for wanted in [r'movsxd rax, dword ptr \[rcx \+ 0x14\]', r'mov ecx, dword ptr \[rcx \+ 0x10\]',
                   r'mov qword ptr \[rcx \+ rdx\*8\], rax', r'inc dword ptr \[r14 \+ 0x14\]']:
        has(texts, wanted, f'thread_scratch.release: {wanted}')
    user = checked(binary, 'thread_scratch.user', scratch['user'])
    texts = [text(i) for i in user]
    targets = {i.operands[0].imm for i in user if i.mnemonic == 'call' and i.operands[0].type == capstone.CS_OP_IMM}
    require({int(scratch['acquire']['rva'], 16), int(scratch['release']['rva'], 16)} <= targets,
            'thread_scratch.user: calls the acquire and the release')
    has(texts, r'mov \w+, qword ptr gs:\[0x58\]', 'thread_scratch.user: reads the TLS array')
    has(texts, rf'mov ecx, {slot:#x}', 'thread_scratch.user: reads the slot')
    has(texts, rf'mov dword ptr \[rax \+ rcx\*{element}\], e\w+', f'thread_scratch.user: stores {element}-byte elements')
    return dict(slot=hex(slot), guard=hex(guard), pool_size=hex(pool), buffer_size=hex(buffer_size), element_size=element)


def verify(binary, section, operator_new=None):
    facts = {}
    candidate_code = {}
    digest, daily = decode(binary, 'daily_update', section['daily_update'])
    require(digest == section['daily_update']['sha256'], 'daily_update: the executable holds different bytes')
    digest, deleting = decode(binary, 'deleting_destructor', section['deleting_destructor'])
    require(digest == section['deleting_destructor']['sha256'], 'deleting_destructor: the executable holds different bytes')
    facts['daily_update'] = check_daily(daily)
    daily_begin = int(section['daily_update']['rva'], 16)
    for candidate in section['candidates']:
        name = candidate['name']
        digest, instructions = decode(binary, name, candidate)
        require(digest == candidate['sha256'], f'{name}: the executable holds different bytes')
        span = binary.enclosing(int(candidate['rva'], 16))
        require(span == (int(candidate['rva'], 16), int(candidate['rva'], 16) + candidate['size']), f'{name}: rva and size are one unwind entry')
        references = direct_references(binary, int(candidate['rva'], 16))
        require(references == [int(candidate['call_site_rva'], 16)],
                f'{name}: its one direct reference is the call site ({[hex(r) for r in references]})')
        require(daily_begin <= references[0] < daily_begin + section['daily_update']['size'], f'{name}: the call site is in the daily update')
        facts[name] = dict(check_site(daily, candidate), arguments=check_arguments(name, instructions))
        candidate_code[name] = instructions
    facts['country_class'] = check_class(binary, section, deleting)
    facts['country_size'] = check_size(binary, section, daily)
    facts['globals'] = check_globals(binary, section)
    for owned in section.get('owned_lists', []):
        facts[f'owned:{owned["name"]}'] = check_owned_list(binary, section, owned, candidate_code)
    if section.get('thread_scratch'):
        require(operator_new is not None, "thread_scratch: needs the split enablers' operator new")
        facts['thread_scratch'] = check_thread_scratch(binary, section['thread_scratch'], operator_new)
    return facts


def describe(binary, section):
    described = {}
    for name, routine in [('daily_update', section['daily_update']), ('deleting_destructor', section['deleting_destructor'])] + \
            [(c['name'], c) for c in section['candidates']]:
        span = binary.enclosing(int(routine['rva'], 16))
        code = binary.read(span[0], span[1] - span[0])
        described[name] = dict(rva=hex(span[0]), size=span[1] - span[0], sha256=hashlib.sha256(code).hexdigest())
    return described


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--manifest', type=Path, required=True)
    parser.add_argument('--exe', default=r'D:\SteamLibrary\steamapps\common\Stellaris\stellaris.exe')
    parser.add_argument('--output', type=Path)
    parser.add_argument('--describe', action='store_true')
    args = parser.parse_args()
    manifest = json.loads(args.manifest.read_text(encoding='utf-8'))
    try:
        binary = Binary(args.exe, expected_sha256=manifest['executable']['sha256'])
    except ValueError as exc:
        parser.exit(2, f'{exc}\n')
    section = manifest.get('country_write_watch')
    if not section:
        parser.exit(3, f'{manifest["build_id"]} has no country_write_watch section\n')
    if args.describe:
        print(json.dumps(describe(binary, section), indent=2))
        return
    try:
        operator_new = manifest.get('split_enablers', {}).get('operator_new', {}).get('rva')
        facts = verify(binary, section, int(operator_new, 16) if operator_new else None)
    except Refused as refused:
        parser.exit(1, f'country_write_watch: refused: {refused}\n')
    result = dict(build_id=manifest['build_id'], status='passed', facts=facts,
                  limits='Static. A candidate reached through a function pointer is not seen here; the hook leaves a call '
                         'unwatched when its first argument does not lead to a registered country. The argument check reads '
                         'each candidate\'s own instructions with a constant frame, not its callees. What a candidate '
                         'touches is the question the running watch answers, not this tool. No game execution.')
    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(result, indent=2) + '\n', encoding='utf-8')
    print('country_write_watch: routines and structural facts match the manifest')
    for name, fact in facts.items():
        print(f'  {name}: {fact}')


if __name__ == '__main__':
    main()
