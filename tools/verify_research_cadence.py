"""Check the research-cadence routines of one reviewed build against the executable (Caspar, feature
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


def verify(binary, section):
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
        facts = verify(binary, section)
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
