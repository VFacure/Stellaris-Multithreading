"""The spam guard's engine facts (src/spam_guard.hpp). Static only; the game is never launched.

    python tools/spam_guard.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json [--write]
    python tools/spam_guard.py --exe <stellaris.exe> --manifest <manifest> --fixture <folder>

Without --write it checks the manifest's `spam_guard` section against the instructions and exits 1 on a difference;
with --write it puts the derived section into the manifest. --fixture writes spam_guard.bin (the guarded routines'
bytes and external references) for tests/spam_guard_test.cpp.

The first guarded operation is the ethics repair (4.6.0), each fact below proven by decoding instructions:

- The cap is the int32 define ETHOS_MAX_POINTS: its registration thunk loads the name into r8 and the global into r9,
  then jumps to the int32 define reader.
- Phase 12 of CCountry::DailyUpdate sums `[[country + E + 0x10] + 8 i] + C` over `[country + E + 0x1c]` entries
  (E: the ethics container, C: an ethic's cost), compares the sum with the cap (`cmp edx, [cap]`), and when it is
  larger calls the repair with rcx = country + E, rdx = country, r8 = a sentinel ethic. That is the one such site.
- The repair (the primary unwind range and its chained ranges) sums the same list, loads the cap into ebp and keeps it
  at [rsp + K], loads its pass limit as `mov eax, imm32` (1,000), and runs its passes. Every pass ends with its one call
  to the recount routine, then `mov r13d, eax ; cmp eax, ebp ; mov eax, [rsp + N] ; jne <loop top>`: the loop goes on
  while the recount differs from the cap. When it equals the cap the routine falls through to its epilogue, which only
  restores registers and returns. So a recount that returns the cap ends the loop exactly as the engine's own exit
  does, and nothing after it reads the value.
- ebp holds the cap at that compare: the only other writes to ebp form one straight-line block inside a pass that ends
  by reloading ebp from [rsp + K].
- The recount routine is a leaf: it sums the same cost field over the same list, writes no memory and returns.
"""
import argparse
import hashlib
import json
import struct
import sys
from pathlib import Path

import capstone

from binary_query import Binary
from code_patches import external_records, text_section
from extract_test_kernels import externals

CAP_DEFINE = b'ETHOS_MAX_POINTS\x00'
FIXTURE_MAGIC = b'SMTSPG01'


# Keys of the spam_guard section another tool writes and checks: `loops` (tools/spam_loops.py).
OTHER_TOOLS_KEYS = {'loops'}


def record(binary, start, size):
    code = binary.read(start, size)
    try:
        found = [dict(kind=k, offset=hex(o), target=hex(t)) for k, o, t in externals(binary, code, start)]
    except SystemExit:
        found = []
    return dict(rva=hex(start), size=size, sha256=hashlib.sha256(code).hexdigest(), externals=found)


def unwind_ranges(binary):
    """(begin, end, primary begin) for every RUNTIME_FUNCTION; chained entries name their primary function."""
    pe = binary.pe
    directory = pe.OPTIONAL_HEADER.DATA_DIRECTORY[3]
    raw = binary.read(directory.VirtualAddress, directory.Size)
    out = []

    def primary(unwind_rva, begin):
        while True:
            head = binary.read(unwind_rva, 4)
            flags, count = head[0] >> 3, head[2]
            if not flags & 0x4:
                return begin
            k = count + (count & 1)
            begin, _, unwind_rva = struct.unpack('<III', binary.read(unwind_rva + 4 + 2 * k, 12))

    for i in range(0, len(raw) - 11, 12):
        begin, end, unwind = struct.unpack_from('<III', raw, i)
        if begin:
            out.append((begin, end, primary(unwind, begin)))
    return out


def routine_extent(ranges, start):
    """Start and size of a routine: its primary range plus the chained ranges that follow it without a gap."""
    own = sorted((b, e) for b, e, p in ranges if p == start)
    if not own or own[0][0] != start:
        raise SystemExit(f'{start:#x}: no unwind range starts there')
    end = own[0][1]
    for b, e in own[1:]:
        if b != end:
            break
        end = e
    return start, end - start


def decode(binary, start, size):
    return list(binary.cs.disasm(binary.read(start, size), start))


def rip_target(ins):
    for op in ins.operands:
        if op.type == capstone.CS_OP_MEM and op.mem.base == capstone.x86.X86_REG_RIP:
            return ins.address + ins.size + op.mem.disp
    return None


def mem(ins):
    for op in ins.operands:
        if op.type == capstone.CS_OP_MEM:
            return ins.reg_name(op.mem.base), op.mem.disp
    return None


def direct_refs(text_rva, text, target):
    hits = []
    for opcode in (b'\xe8', b'\xe9'):
        i = text.find(opcode)
        while i != -1:
            if i + 5 <= len(text) and text_rva + i + 5 + struct.unpack_from('<i', text, i + 1)[0] == target:
                hits.append((text_rva + i, 'call' if opcode == b'\xe8' else 'jmp'))
            i = text.find(opcode, i + 1)
    return sorted(hits)


def string_rva(binary, raw):
    at = binary.data.find(raw)
    if at < 0 or binary.data.find(raw, at + 1) >= 0:
        raise SystemExit(f'{raw!r}: not exactly one copy in the image')
    return binary.pe.get_rva_from_offset(at)


def derive(binary, manifest):
    problems = []
    text_rva, text = text_section(binary)
    ranges = unwind_ranges(binary)
    reader = int(manifest['defines']['readers']['int32']['rva'], 16)

    # 1. The cap: the ETHOS_MAX_POINTS registration thunk.
    name_rva = string_rva(binary, CAP_DEFINE)
    cap = thunk = None
    for at in range(0, len(text) - 7):
        if text[at:at + 3] == b'\x4c\x8d\x05' and text_rva + at + 7 + struct.unpack_from('<i', text, at + 3)[0] == name_rva:
            ins = decode(binary, text_rva + at - 0x13, 0x30)
            jumps = [i for i in ins if i.mnemonic == 'jmp']
            # Only this thunk's own loads: the ones before its jump (the next thunk follows the padding).
            own = [i for i in ins if not jumps or i.address < jumps[0].address]
            loads = {i.op_str.split(',')[0]: rip_target(i) for i in own if i.mnemonic == 'lea'}
            if loads.get('r8') == name_rva and jumps and jumps[0].operands[0].imm == reader and 'r9' in loads:
                if cap is not None:
                    problems.append('ETHOS_MAX_POINTS: more than one registration thunk')
                cap, thunk = loads['r9'], text_rva + at
    if cap is None:
        return None, ['ETHOS_MAX_POINTS: no registration thunk loads it with the int32 reader']

    # 2. Phase 12: `cmp edx, [cap] ; jle ; lea rcx, [rdi + E] ; mov r8, [S] ; mov rdx, rdi ; call R`.
    sites = []
    for at in range(0, len(text) - 6):
        if text[at:at + 2] != b'\x3b\x15' or text_rva + at + 6 + struct.unpack_from('<i', text, at + 2)[0] != cap:
            continue
        ins = decode(binary, text_rva + at, 0x30)
        if [i.mnemonic for i in ins[:6]] != ['cmp', 'jle', 'lea', 'mov', 'mov', 'call']:
            continue
        lea, load, rdx, call = ins[2], ins[3], ins[4], ins[5]
        if mem(lea) and mem(lea)[0] == 'rdi' and lea.op_str.startswith('rcx,') and load.op_str.startswith('r8,') and \
                rip_target(load) and rdx.op_str == 'rdx, rdi':
            sites.append((call.address, mem(lea)[1], rip_target(load), call.operands[0].imm))
    if len(sites) != 1:
        return None, [f'phase 12: {len(sites)} sites compare a sum with the cap and call a repair (expected 1)']
    site, container, sentinel, repair = sites[0]
    # The sum before the compare reads the container's list (+0x10), count (+0x1c) and each entry's cost.
    before = decode(binary, site - 0x4d, 0x4d)
    list_reads = [i for i in before if mem(i) == ('rdi', container + 0x10)]
    count_reads = [i for i in before if mem(i) == ('rdi', container + 0x1c)]
    costs = {mem(i)[1] for i in before if i.mnemonic == 'add' and mem(i) and mem(i)[0] == 'rax'}
    if not list_reads or not count_reads or len(costs) != 1:
        problems.append('phase 12: the sum before the compare does not read the container list, count and one cost')
    cost = costs.pop() if len(costs) == 1 else 0
    caller = next((p for b, e, p in ranges if b <= site < e), None)
    caller_start, caller_size = routine_extent(ranges, caller)

    # 3. The repair.
    start, size = routine_extent(ranges, repair)
    code = decode(binary, start, size)
    if sum(i.size for i in code) != size:
        problems.append('repair: incomplete decode')
    cap_loads = [i for i in code if i.mnemonic == 'mov' and i.op_str.startswith('ebp,') and rip_target(i) == cap]
    keeps = [i for i in code if i.mnemonic == 'mov' and i.op_str.endswith(', ebp') and mem(i) and mem(i)[0] == 'rsp']
    if len(cap_loads) != 1 or len(keeps) != 1:
        problems.append('repair: the cap is not loaded into ebp once and kept once on the stack')
    keep = mem(keeps[0])[1] if keeps else None
    calls = [i for i in code if i.mnemonic == 'call' and i.operands[0].type == capstone.CS_OP_IMM]
    recount_candidates = [i for i in calls if any(
        n.mnemonic == 'mov' and n.op_str == 'r13d, eax' for n in code[code.index(i) + 1:code.index(i) + 3])]
    if len(recount_candidates) != 1:
        return None, problems + [f'repair: {len(recount_candidates)} calls feed r13d (expected the one recount)']
    recount_call = recount_candidates[0]
    recount = recount_call.operands[0].imm
    k = code.index(recount_call)
    tail = code[k + 1:k + 6]
    shape = [i.mnemonic for i in tail]
    if shape != ['mov', 'mov', 'cmp', 'mov', 'jne'] or tail[1].op_str != 'r13d, eax' or tail[2].op_str != 'eax, ebp' or \
            not tail[3].op_str.startswith('eax, '):
        problems.append(f'repair: the recount is not followed by mov r13d, eax ; cmp eax, ebp ; mov eax, [..] ; jne')
    loop_top = tail[4].operands[0].imm if shape and shape[-1] == 'jne' else 0
    top = next((i for i in code if i.address == loop_top), None)
    if not top or top.mnemonic != 'test' or top.op_str != 'eax, eax':
        problems.append('repair: the back edge does not reach the pass counter test')
    # The pass limit: the one immediate load of eax before the loop top (the later ones are division constants).
    limits = [i for i in code if i.address < loop_top and i.mnemonic == 'mov' and i.op_str.startswith('eax, ') and
              i.operands[1].type == capstone.CS_OP_IMM]
    if len(limits) != 1:
        problems.append(f'repair: {len(limits)} immediate loads of eax before the loop (expected the pass limit only)')
    pass_limit = limits[0].operands[1].imm if limits else 0
    decrements = [i for i in code if i.mnemonic == 'dec' and i.op_str == 'eax' and loop_top < i.address < loop_top + 16]
    if len(decrements) != 1:
        problems.append('repair: the pass counter is not decremented right after the loop top')
    # The fall-through after the back edge restores registers and returns, reading nothing the recount gave.
    after = [i for i in code if i.address > tail[4].address]
    if not after or after[-1].mnemonic != 'ret' or any(i.mnemonic not in ('mov', 'add', 'pop', 'ret') for i in after) or \
            any('r13' in i.op_str and i.mnemonic != 'pop' for i in after):
        problems.append('repair: the code after the back edge does more than restore registers and return')
    # ebp is the cap at the compare: other writes to ebp form one block that ends by reloading [rsp + keep].
    writers = [i for i in code if i.op_str.split(',')[0] in ('ebp', 'rbp') and i.mnemonic in ('mov', 'sar', 'add', 'sub', 'imul', 'lea', 'xor', 'shr')]
    reloads = [i for i in writers if mem(i) == ('rsp', keep)]
    block = [i for i in writers if i not in reloads and i not in cap_loads]
    if len(reloads) != 1 or not block:
        problems.append('repair: ebp is not reloaded from the kept cap exactly once')
    else:
        lo, hi = block[0].address, reloads[0].address
        if any(not lo <= i.address < hi for i in block):
            problems.append('repair: a write to ebp lies outside the block that ends with the reload')
        for i in code:
            if lo <= i.address < hi and i.mnemonic.startswith('j') and i.operands[0].type == capstone.CS_OP_IMM:
                if not lo <= i.operands[0].imm <= hi:
                    problems.append(f'repair: {i.address:#x} leaves the ebp block before the reload')
        for i in code:
            if not lo <= i.address < hi and i.mnemonic.startswith('j') and i.operands[0].type == capstone.CS_OP_IMM:
                if lo < i.operands[0].imm < hi:
                    problems.append(f'repair: {i.address:#x} jumps into the ebp block')
    prologue = code[:12]
    if not any(mem(i) == ('rcx', 0x10) for i in prologue) or not any(mem(i) == ('r14', 0x1c) for i in prologue):
        problems.append('repair: the prologue does not sum the container list and count')

    # 4. The recount: a leaf summing the same field.
    leaf = []
    for i in binary.cs.disasm(binary.read(recount, 0x80), recount):
        leaf.append(i)
        if i.mnemonic == 'ret':
            break
    recount_size = sum(i.size for i in leaf)
    if not leaf or leaf[-1].mnemonic != 'ret' or any(i.mnemonic == 'call' for i in leaf) or \
            not any(mem(i) == ('rcx', 0x10) for i in leaf) or not any(mem(i) == ('rcx', 0x1c) for i in leaf) or \
            not any(i.mnemonic == 'add' and mem(i) and mem(i)[1] == cost for i in leaf):
        problems.append('recount: not a leaf summing the container list cost')
    if any(i.operands and i.operands[0].type == capstone.CS_OP_MEM for i in leaf if i.mnemonic in ('mov', 'add', 'sub', 'inc', 'dec')):
        problems.append('recount: writes memory')

    repair_callers = direct_refs(text_rva, text, repair)
    recount_callers = direct_refs(text_rva, text, recount)
    if (site, 'call') not in repair_callers:
        problems.append('repair: the phase 12 site is not among its callers')
    if [c for c in recount_callers if start <= c[0] < start + size] != [(recount_call.address, 'call')]:
        problems.append('recount: not called exactly once inside the repair')

    weekly = manifest.get('weekly_ai', {})
    if not weekly.get('country_id_offset'):
        problems.append('the manifest has no weekly_ai.country_id_offset (the scope key)')
    facts = dict(
        ethics_repair=dict(
            caller=record(binary, caller_start, caller_size),
            entry_site=hex(site), entry_resume=hex(site + 5),
            entry=record(binary, start, size),
            pass_routine=record(binary, recount, recount_size),
            pass_site=hex(recount_call.address), pass_resume=hex(recount_call.address + 5),
            cap_rva=hex(cap), cap_thunk=hex(thunk), sentinel_rva=hex(sentinel),
            container_offset=hex(container), list_offset='0x10', count_offset='0x1c', cost_offset=hex(cost),
            country_id_offset=weekly.get('country_id_offset', '0x0'), pass_limit=pass_limit,
            entry_callers=[hex(a) for a, _ in repair_callers], pass_callers=[hex(a) for a, _ in recount_callers],
            note=('The ethics repair (ethic.cpp). Phase 12 of CCountry::DailyUpdate calls it when a country\'s ethic '
                  'points exceed ETHOS_MAX_POINTS; every pass re-weighs the ethics through script, draws random '
                  'numbers, moves one ethic and calls the recount; the loop goes on while the recount differs from the '
                  'cap, up to pass_limit passes. tools/spam_guard.py proves every fact.')))
    return facts, problems


def fixture(binary, manifest, output):
    section = manifest['spam_guard']['ethics_repair']
    data = bytearray(FIXTURE_MAGIC)
    for key in ('entry', 'pass_routine'):
        routine = section[key]
        rva, size = int(routine['rva'], 16), routine['size']
        code = binary.read(rva, size)
        if len(code) != size or hashlib.sha256(code).hexdigest() != routine['sha256']:
            raise SystemExit(f'{key}: bytes differ from the reviewed manifest')
        records = external_records(binary, code, rva)
        data += struct.pack('<QII', rva, size, len(records)) + code
        for kind, offset, disp_at, target in records:
            data += struct.pack('<IIIQ', kind, offset, disp_at, target)
    output.mkdir(parents=True, exist_ok=True)
    (output / 'spam_guard.bin').write_bytes(bytes(data))
    meta = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                fixture='spam_guard.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'spam_guard_fixture.json').write_text(json.dumps(meta, indent=2) + '\n', encoding='utf-8', newline='\n')
    print('Wrote spam_guard.bin; game was not launched')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', required=True)
    parser.add_argument('--manifest', required=True, type=Path)
    parser.add_argument('--write', action='store_true')
    parser.add_argument('--fixture', type=Path)
    args = parser.parse_args()
    manifest = json.loads(args.manifest.read_text(encoding='utf-8'))
    binary = Binary(args.exe, expected_sha256=manifest['executable']['sha256'])
    if args.fixture:
        fixture(binary, manifest, args.fixture)
        return 0
    facts, problems = derive(binary, manifest)
    if problems:
        print('\n'.join(f'FAIL: {p}' for p in problems))
        return 1
    # The section's `loops` list belongs to tools/spam_loops.py: kept on --write, and left out of the comparison.
    owned = {k: v for k, v in (manifest.get('spam_guard') or {}).items() if k in OTHER_TOOLS_KEYS}
    if args.write:
        manifest['spam_guard'] = dict(facts, **owned)
        args.manifest.write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8', newline='\n')
        print('spam_guard: section written')
        return 0
    held = {k: v for k, v in (manifest.get('spam_guard') or {}).items() if k not in OTHER_TOOLS_KEYS}
    if held != facts:
        print('FAIL: the manifest spam_guard section differs from the instructions')
        return 1
    e = facts['ethics_repair']
    print(f'spam_guard: every fact matches (ethics repair {e["entry"]["rva"]}, {e["entry"]["size"]} bytes, pass limit '
          f'{e["pass_limit"]}, called at {e["entry_site"]}; recount {e["pass_routine"]["rva"]} at {e["pass_site"]}; '
          f'cap {e["cap_rva"]})')
    return 0


if __name__ == '__main__':
    sys.exit(main())
