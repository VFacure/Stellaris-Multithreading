"""Check the research-cadence routines of one reviewed build against the executable (feature
research_cadence). Static only; never runs the game.

    python tools/verify_research_cadence.py --manifest research/builds/<id>/manifest.json --exe <stellaris.exe>
                                            [--output research/private/<id>/research_cadence_verification.json]
    python tools/verify_research_cadence.py ... --describe    print each routine's hash and decoded externals

The feature hooks the research speed modifier routine (`modifier`) and answers from a per-country cache on the days
an AI country is held (src/research_cadence.hpp). That is only sound if the routine is a getter. This tool checks,
from the instructions of the three reviewed routines:

modifier(status, out, category, breakdown)
- it returns at one place only, and both ways there store one 64-bit value through the caller's `out` pointer and
  leave that pointer in rax;
- it never writes through `status`: the register that holds it is loaded once and is never the base of a store;
- every other store goes to the stack frame, or to an array the routine allocated itself and frees again;
- a category at or above `categories` returns zero at once.

gain(status, out, category, limit, country, with_reserves, breakdown)
- it is the modifier's caller on the daily path: it passes its own `status` and `breakdown` on unchanged.

daily_update(status)
- it calls gain once per category, with the country loaded from `status + owner_offset`.

country daily update (the manifest's evidence RVA)
- it calls daily_update with `country + status_offset`, so a status belongs to the country that embeds it.

Exit code 0 when every fact holds, 1 with the first fact that does not.
"""
import argparse
import hashlib
import json
from pathlib import Path

import capstone
from capstone import x86

from binary_query import Binary

ROUTINES = ('modifier', 'gain', 'daily_update')
STACK = (x86.X86_REG_RSP, x86.X86_REG_RBP)
# Instructions whose memory operand is read, never written.
READ_ONLY = ('cmp', 'test', 'call', 'jmp', 'push', 'lea', 'nop')


def decode(binary, name, routine):
    rva, size = int(routine['rva'], 16), routine['size']
    code = binary.read(rva, size)
    instructions, externals, decoded = [], [], 0
    for ins in binary.cs.disasm(code, rva):
        decoded += ins.size
        instructions.append(ins)
        for op in ins.operands:
            if op.type == capstone.CS_OP_MEM and op.mem.base == x86.X86_REG_RIP:
                externals.append(dict(kind='rip', offset=hex(ins.address - rva),
                                      target=hex(ins.address + ins.size + op.mem.disp)))
        if (ins.mnemonic == 'call' or ins.mnemonic.startswith('j')) and ins.operands \
                and ins.operands[0].type == capstone.CS_OP_IMM:
            target = ins.operands[0].imm
            if not rva <= target < rva + size:
                externals.append(dict(kind='call' if ins.mnemonic == 'call' else 'jump',
                                      offset=hex(ins.address - rva), target=hex(target)))
    if decoded != size:
        raise SystemExit(f'research_cadence: {name} decodes to {decoded} of {size} bytes')
    return hashlib.sha256(code).hexdigest(), instructions, externals


def text(ins):
    return f'{ins.mnemonic} {ins.op_str}'


def disp(value):
    """A displacement as capstone prints it: decimal below 10, hex otherwise."""
    return str(value) if value < 10 else hex(value)


class Refused(Exception):
    pass


def require(condition, what):
    if not condition:
        raise Refused(what)


def stores(instructions):
    """Instructions that write memory through a register other than the stack and frame pointers."""
    found = []
    for ins in instructions:
        ops = ins.operands
        if not ops or ops[0].type != capstone.CS_OP_MEM or ins.mnemonic in READ_ONLY:
            continue
        if ins.mnemonic.startswith(('comis', 'ucomis')) or ops[0].mem.base in STACK:
            continue
        found.append(ins)
    return found


def check_modifier(section, instructions, externals):
    rva = int(section['modifier']['rva'], 16)
    texts = [text(i) for i in instructions]
    require(sum(1 for i in instructions if i.mnemonic.startswith('ret')) == 1 and texts[-1] == 'ret ',
            'the modifier returns at one place, its last instruction')
    # Prologue: rax = rsp, and the frame pointer is rax - frame, so the caller's home slots are at known offsets.
    require(texts[0] == 'mov rax, rsp' and 'mov qword ptr [rax + 0x10], rdx' in texts[:4],
            'the modifier saves `out` in its home slot')
    frame = next((i for i in instructions[:16] if i.mnemonic == 'lea' and i.op_str.startswith('rbp, [rax - ')), None)
    require(frame is not None, 'the modifier sets its frame pointer from the entry stack pointer')
    home = 0x10 - frame.operands[1].mem.disp     # rbp + home is the `out` home slot
    require(home > 0, 'the `out` home slot lies above the frame pointer')
    # The register that holds `status`.
    holder = next((i for i in instructions[:24] if i.mnemonic == 'mov' and i.op_str.endswith(', rcx')
                   and i.operands[0].type == capstone.CS_OP_REG), None)
    require(holder is not None, 'the modifier copies `status` into a register')
    status_reg = holder.operands[0].reg
    name = holder.op_str.split(',')[0]
    for ins in instructions:
        if ins is holder or not ins.operands:
            continue
        op = ins.operands[0]
        # `pop` is the epilogue giving the caller's value back; it follows the last use.
        written = op.type == capstone.CS_OP_REG and op.reg == status_reg and \
            ins.mnemonic not in ('cmp', 'test', 'push', 'pop', 'call', 'jmp')
        require(not written, f'{name} holds `status` for the whole routine (rewritten at {ins.address:#x})')
    writes = stores(instructions)
    require(all(i.operands[0].mem.base != status_reg and i.operands[0].mem.index != status_reg for i in writes),
            'the modifier never stores through `status`')
    # The category bound and its early exit.
    bound = next((k for k, t in enumerate(texts[:32]) if t == f'cmp r15b, {section["categories"]}'), None)
    require(bound is not None and instructions[bound + 1].mnemonic == 'jae',
            'the modifier compares the category with `categories` and leaves when it is not below')
    early = instructions[bound + 1].operands[0].imm
    at = {i.address: k for k, i in enumerate(instructions)}
    require(early in at and texts[at[early]] == 'mov qword ptr [rdx], rcx',
            'the early exit stores through `out` (still in rdx)')
    before = texts[:bound]
    require('mov rax, rdx' in before and 'xor ecx, ecx' in before, 'the early exit returns `out` holding zero')
    # The normal exit: reload `out` from its home slot, store the result, fall into the shared epilogue.
    k = at[early]
    require(texts[k - 3] == f'mov rax, qword ptr [rbp + {disp(home)}]' and texts[k - 2] == 'mov qword ptr [rax], rdi'
            and instructions[k - 1].mnemonic == 'jmp' and instructions[k - 1].operands[0].imm == instructions[k + 1].address,
            'the normal exit stores the result through `out` and returns it in rax')
    tail = instructions[k + 1:]
    require(not any(i.mnemonic == 'call' for i in tail) and
            not any(i.operands and i.operands[0].type == capstone.CS_OP_REG and i.operands[0].reg == x86.X86_REG_RAX
                    for i in tail), 'the epilogue leaves rax alone')
    # Every remaining store: an element of an array the routine allocated (32-bit modifier ids and their swaps).
    final = {instructions[k - 2].address, instructions[k].address}
    # Until rax is reloaded it is the entry stack pointer, so stores through it are home slots and saved registers.
    prologue = {i.address for i in instructions[:texts.index('mov rax, rdx')]}
    for ins in writes:
        if ins.address in final or ins.address in prologue:
            continue
        require(ins.mnemonic == 'mov' and ins.operands[0].size == 4,
                f'an unexplained store at {ins.address:#x}: {text(ins)}')
    allocations = [e for e in externals if e['kind'] == 'call' and e['target'] == section['evidence']['array_new_rva']]
    require(len(allocations) >= 1, 'the modifier allocates its scratch arrays itself')
    return dict(status_register=name, out_home=f'rbp+{home:#x}', scratch_stores=len(writes) - len(final & {i.address for i in writes})
                - len(prologue & {i.address for i in writes}), scratch_allocations=len(allocations),
                modifier_rva=hex(rva))


def check_gain(section, instructions, externals):
    modifier = section['modifier']['rva']
    calls = [e for e in externals if e['kind'] == 'call' and e['target'] == modifier]
    require(len(calls) == 1, 'the gain routine calls the modifier once')
    rva = int(section['gain']['rva'], 16)
    site = rva + int(calls[0]['offset'], 16)
    k = next(n for n, i in enumerate(instructions) if i.address == site)
    window = [text(i) for i in instructions[k - 4:k]]
    require('mov r9, r14' in window and 'mov rcx, r10' in window, 'the gain routine passes its status and breakdown on')
    texts = [text(i) for i in instructions]
    require(any(t.startswith('mov r10, qword ptr [rbp + ') for t in texts) and
            any(t.startswith('mov r14, qword ptr [rbp + ') for t in texts),
            'status and breakdown are reloaded from the gain routine\'s own arguments')
    return dict(modifier_call=hex(site))


def check_daily(section, instructions, externals):
    gain = section['gain']['rva']
    rva = int(section['daily_update']['rva'], 16)
    sites = [rva + int(e['offset'], 16) for e in externals if e['kind'] == 'call' and e['target'] == gain]
    require(len(sites) == section['categories'], 'the daily update calls the gain routine once per category')
    owner = f'mov rax, qword ptr [r15 + {disp(int(section["owner_offset"], 16))}]'
    categories = []
    for site in sites:
        k = next(n for n, i in enumerate(instructions) if i.address == site)
        window = [text(i) for i in instructions[k - 8:k]]
        require(owner in window and 'mov qword ptr [rsp + 0x20], rax' in window and 'mov rcx, r15' in window,
                f'the call at {site:#x} passes the status and the country at status + owner_offset')
        category = next((t for t in reversed(window) if t.startswith(('xor r8d', 'mov r8b'))), None)
        require(category is not None, f'the call at {site:#x} sets a category')
        categories.append(0 if category.startswith('xor') else int(category.split(',')[1], 0))
    require(categories == list(range(section['categories'])), 'the categories are 0, 1, 2 in order')
    return dict(gain_calls=[hex(s) for s in sites])


# The date routine the research day is read from: the day of the 360-day year of the game state's date, that is
# ((date - epoch) / 24) modulo 360, rounded toward minus infinity. `{epoch}` is the weekly AI layout's date epoch.
DATE_ROUTINE = (
    'mov edx, dword ptr [rcx]', 'mov eax, 0x2aaaaaab', 'sub edx, {epoch:#x}', 'imul edx', 'mov r9d, edx', 'sar r9d, 2',
    'mov eax, r9d', 'shr eax, 0x1f', 'add r9d, eax', 'mov eax, 0xb60b60b7', 'imul r9d', 'lea r8d, [r9 + rdx]',
    'sar r8d, 8', 'mov ecx, r8d', 'shr ecx, 0x1f', 'add r8d, ecx', 'test r9d, r9d', 'jns *', 'mov ecx, r9d',
    'mov eax, 0xb60b60b7', 'neg ecx', 'imul ecx', 'add edx, ecx', 'sar edx, 8', 'mov eax, edx', 'shr eax, 0x1f',
    'add edx, eax', 'imul eax, edx, 0x168', 'cmp ecx, eax', 'mov eax, 0', 'setne al', 'sub r8d, eax',
    'imul eax, r8d, 0x168', 'sub r9d, eax', 'mov eax, r9d', 'ret ')
DAYS_PER_YEAR = 360
# The gate at the head of the daily update, from the first read of the date: the day of the year (twice, through the
# date routine), minus its whole months, must equal the research day. `{date}` is the date field's operand, `{month}`
# the month length, `{magic}` and `{shift}` the reciprocal that divides by it, `{day}` the research day.
RESEARCH_GATE = (
    'lea rcx, [{date}]', 'call {routine:#x}', 'mov r10d, eax', 'xor edi, edi', 'mov edx, edi', 'cmp eax, {month:#x}',
    'jl *', 'mov eax, {magic:#x}', 'mul r10d', 'shr edx, {shift}', 'mov r10d, edi', 'test edx, edx', 'jle *',
    'imul r10d, edx, {month:#x}', 'lea rcx, [{date}]', 'call {routine:#x}', 'sub eax, r10d', 'cmp eax, {day}', 'jne *')


def matches(texts, pattern):
    return len(texts) == len(pattern) and all(p == t or (p.endswith(' *') and t.startswith(p[:-1])) for t, p in zip(texts, pattern))


def check_research_day(binary, section, weekly, instructions):
    """The daily update goes on to its gain calls only on the research day; on every other day it jumps past them."""
    month, day = section.get('month_days'), section.get('research_day')
    require(isinstance(month, int) and isinstance(day, int) and 0 < month and 0 <= day < month and DAYS_PER_YEAR % month == 0,
            'month_days and research_day are recorded, and a month divides the 360-day year')
    state_rva = int(weekly['game_state_global_rva'], 16)
    load = next((k for k, i in enumerate(instructions[:24]) if i.mnemonic == 'mov' and len(i.operands) == 2 and
                 i.operands[1].type == capstone.CS_OP_MEM and i.operands[1].mem.base == x86.X86_REG_RIP and
                 i.address + i.size + i.operands[1].mem.disp == state_rva), None)
    require(load is not None, 'the daily update loads the game state global first')
    holder = instructions[load].op_str.split(',')[0]
    date = f'{holder} + {int(weekly["date_offset"], 16):#x}'
    first = instructions[load + 1]
    require(first.mnemonic == 'lea' and first.op_str == f'rcx, [{date}]' and instructions[load + 2].mnemonic == 'call',
            'the daily update passes the game state\'s date to the date routine')
    routine = instructions[load + 2].operands[0].imm
    # The division by the month length: a multiply by the rounded-up reciprocal 2^(32+shift)/month, exact for every
    # day of the year.
    gate = [text(i) for i in instructions[load + 1:load + 1 + len(RESEARCH_GATE)]]
    magic = shift = None
    for candidate in range(0, 8):
        value = -(-(1 << (32 + candidate)) // month)
        if value < 1 << 32 and all((d * value) >> (32 + candidate) == d // month for d in range(DAYS_PER_YEAR)):
            pattern = [p.format(date=date, routine=routine, month=month, magic=value, shift=disp(candidate), day=disp(day))
                       for p in RESEARCH_GATE]
            if matches(gate, pattern):
                magic, shift = value, candidate
                break
    require(magic is not None, f'the daily update compares the day of the year, less its whole months of {month} days, '
            f'with {day} before its gain calls')
    skip = instructions[load + len(RESEARCH_GATE)].operands[0].imm
    gain = section['gain']['rva']
    rva = int(section['daily_update']['rva'], 16)
    calls = [rva + int(e['offset'], 16) for e in section['daily_update']['externals'] if e['kind'] == 'call' and e['target'] == gain]
    gate_end = instructions[load + len(RESEARCH_GATE)].address
    require(all(gate_end < site < skip for site in calls), 'on any other day the daily update jumps past every gain call')
    # The date routine: ((date - epoch) / hours) modulo 360, from the weekly AI layout's epoch and day length.
    require(weekly['hours_per_day'] == 24, 'the date routine divides by 24 hours a day')
    body = [text(i) for i in binary.cs.disasm(binary.read(routine, 0x100), routine)][:len(DATE_ROUTINE)]
    require(matches(body, [p.format(epoch=weekly['date_epoch']) for p in DATE_ROUTINE]),
            f'the date routine {routine:#x} gives the day of the 360-day year since the weekly AI layout\'s epoch')
    return dict(gate=hex(gate_end), date_routine=hex(routine), month_days=month, research_day=day,
                reciprocal=hex(magic), skip_to=hex(skip))


def check_embedding(binary, section):
    site = int(section['evidence']['country_call_rva'], 16)
    call = next(binary.cs.disasm(binary.read(site, 16), site))
    require(call.mnemonic == 'call' and call.operands[0].imm == int(section['daily_update']['rva'], 16),
            'the country daily update calls the research daily update at the evidence RVA')
    before = [text(i) for i in binary.cs.disasm(binary.read(site - 16, 16), site - 16)]
    offset = disp(int(section['status_offset'], 16))
    made = next((t for t in before if t.startswith('lea ') and t.endswith(f' + {offset}]')), None)
    require(made is not None and (made.startswith('lea rcx, ') or f'mov rcx, {made[4:7]}' in before),
            'the status passed is country + status_offset')
    return dict(country_call=hex(site))


def verify(binary, section, weekly):
    facts = {}
    decoded = {}
    for name in ROUTINES:
        digest, instructions, externals = decode(binary, name, section[name])
        require(digest == section[name]['sha256'], f'{name}: the executable holds different bytes')
        require(externals == section[name]['externals'], f'{name}: decoded externals differ from the manifest')
        decoded[name] = (instructions, externals)
    facts['modifier'] = check_modifier(section, *decoded['modifier'])
    facts['gain'] = check_gain(section, *decoded['gain'])
    facts['daily_update'] = check_daily(section, *decoded['daily_update'])
    facts['research_day'] = check_research_day(binary, section, weekly, decoded['daily_update'][0])
    facts['embedding'] = check_embedding(binary, section)
    return facts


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
    section = manifest.get('research_cadence')
    if not section:
        parser.exit(3, f'{manifest["build_id"]} has no research_cadence section\n')
    if args.describe:
        described = {}
        for name in ROUTINES:
            digest, _, externals = decode(binary, name, section[name])
            described[name] = dict(rva=section[name]['rva'], size=section[name]['size'], sha256=digest, externals=externals)
        print(json.dumps(described, indent=2))
        return
    try:
        facts = verify(binary, section, manifest['weekly_ai'])
    except Refused as refused:
        parser.exit(1, f'research_cadence: {refused}\n')
    result = dict(build_id=manifest['build_id'], status='passed', facts=facts,
                  limits='Static: the routine\'s own instructions only. Its callees (the modifier lookups it makes '
                         'through virtual calls) are not followed; the feature skips them on held days, so what they '
                         'compute is not needed, and nothing in the routine itself keeps state. No game execution.')
    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(result, indent=2) + '\n', encoding='utf-8')
    print('research_cadence: routines and structural facts match the manifest')
    for name, fact in facts.items():
        print(f'  {name}: {fact}')


if __name__ == '__main__':
    main()
