"""Discovery report for the AI planner's day counters (feature weekly_ai) and for the contact test of C6 (feature
ai_unmet_monthly). Static only; the game is never launched.

    python tools/ai_cadence.py --exe <stellaris.exe> --expected-sha256 <hash> --manifest research/builds/<id>/manifest.json
                               --output <report.json>
    python tools/ai_cadence.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json --output research/private/<id>

Every value is read from the instructions, and the second form compares them with the reviewed manifest and writes
the test fixture ai_cadence.bin (the planner, the relation routine and the routine it calls on its slow path).

1. The day counters. The base AI planner (weekly_ai.planner, which weekly_ai gates) ends, after the AI's daily virtual
   update, with three blocks of the same shape, one per period:
       dec dword [rdi+C] ; cmp dword [rdi+C],0 ; jg next ; mov rax,[rdi] ; mov rcx,rdi ; call [rax+S] ; mov dword [rdi+C],R
   week (R = 7), month (R = 30) and year (R = 360), in that order. On a day the gate holds the planner, the hook must
   run exactly these blocks, so the AI's weekly, monthly and yearly updates keep their days. The tool proves the blocks
   are the planner's last work before its scratch-array clean-up: nothing between them, and none of their registers
   read again after the third.
2. The contact test. The script trigger has_communications (registered by name; its evaluator is the one other routine
   that loads that name) calls a relation routine as (country, out, other) and tests bit B of the dword it returns:
   `call REL ; mov eax,[rax] ; shr eax,B ; and al,1`. The relation routine reads the country's flag table for the other
   country's index on its fast path and the diplomacy store on its slow path; both only read.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

import capstone

from binary_query import Binary
from code_patches import routine_of
from extract_test_kernels import externals

PERIODS = (('week', 7), ('month', 30), ('year', 360))


def decode(binary, rva, size):
    return list(binary.cs.disasm(binary.read(rva, size), rva))


def routine_record(binary, rva):
    start, size = routine_of(binary, rva)
    if start != rva:
        raise SystemExit(f'{rva:#x} is not the start of its routine ({start:#x})')
    code = binary.read(rva, size)
    return dict(rva=hex(rva), size=size, sha256=hashlib.sha256(code).hexdigest(),
                externals=[dict(kind=k, offset=hex(o), target=hex(t)) for k, o, t in externals(binary, code, rva)])


def mem(op):
    return op.type == capstone.CS_OP_MEM


def counters(binary, planner_rva, planner_size):
    ins = decode(binary, planner_rva, planner_size)
    found = []
    i = 0
    while i + 6 < len(ins):
        a = ins[i:i + 7]
        if (a[0].mnemonic == 'dec' and mem(a[0].operands[0]) and a[0].operands[0].mem.base == capstone.x86.X86_REG_RDI and
                a[1].mnemonic == 'cmp' and a[1].op_str == a[0].op_str + ', 0' and a[2].mnemonic == 'jg' and
                a[3].op_str == 'rax, qword ptr [rdi]' and a[4].op_str == 'rcx, rdi' and a[5].mnemonic == 'call' and
                a[5].op_str.startswith('qword ptr [rax + ') and a[6].mnemonic == 'mov' and
                a[6].op_str.startswith(a[0].op_str + ', ')):
            offset = a[0].operands[0].mem.disp
            slot = a[5].operands[0].mem.disp
            reset = a[6].operands[1].imm
            if a[2].operands[0].imm != a[6].address + a[6].size:
                raise SystemExit(f'{a[0].address:#x}: the counter branch does not skip exactly the update')
            found.append(dict(offset=offset, reset=reset, slot=slot, first=a[0].address, last=a[6].address + a[6].size))
            i += 7
        else:
            i += 1
    if [c['reset'] for c in found] != [r for _, r in PERIODS]:
        raise SystemExit(f'planner: counters {[c["reset"] for c in found]}, expected 7, 30, 360 in that order')
    for before, after in zip(found, found[1:]):
        if before['last'] != after['first']:
            raise SystemExit('planner: something runs between two counter blocks')
    if len({c['offset'] for c in found}) != 3 or len({c['slot'] for c in found}) != 3:
        raise SystemExit('planner: the counters must be three distinct fields and slots')
    # The daily update: mov rax,[rdi] ; mov rcx,rdi ; call [rax+D] right before the first block.
    first = next(k for k, x in enumerate(ins) if x.address == found[0]['first'])
    daily = ins[first - 3:first]
    if not (daily[0].op_str == 'rax, qword ptr [rdi]' and daily[1].op_str == 'rcx, rdi' and daily[2].mnemonic == 'call' and
            daily[2].op_str.startswith('qword ptr [rax + ')):
        raise SystemExit('planner: the daily virtual update does not precede the counters')
    # After the third block the planner only restores its scratch array: rdi (the AI object) is never read again.
    end = next(k for k, x in enumerate(ins) if x.address == found[-1]['last'])
    for x in ins[end:]:
        if 'rdi' in x.op_str and not x.op_str.startswith('rdi, qword ptr [rbp'):
            raise SystemExit(f'{x.address:#x}: the planner reads the AI object after its counters')
    return found, daily[2].operands[0].mem.disp


def contact(binary):
    refs = [r for r in binary.refs(r'^has_communications$')]
    evaluators = [r for r in refs if r['function'] and int(r['function'][0], 16) > 0x1a00000]
    registrars = [r for r in refs if r not in evaluators]
    if len(evaluators) != 1 or len(registrars) != 1:
        raise SystemExit(f'has_communications: {len(evaluators)} evaluators and {len(registrars)} registrars (expected 1 and 1)')
    start = int(evaluators[0]['function'][0], 16)
    end = int(evaluators[0]['function'][1], 16)
    ins = decode(binary, start, end - start)
    for k, x in enumerate(ins):
        if (x.mnemonic == 'call' and x.operands[0].type == capstone.CS_OP_IMM and k + 3 < len(ins) and
                ins[k + 1].op_str == 'eax, dword ptr [rax]' and ins[k + 2].mnemonic == 'shr' and
                ins[k + 2].op_str.startswith('eax, ') and ins[k + 3].op_str == 'al, 1'):
            relation = x.operands[0].imm
            bit = ins[k + 2].operands[1].imm
            # The arguments: rcx the scoped country, r8 the other, rdx a local out slot.
            setup = [y.op_str for y in ins[k - 3:k]]
            if setup != ['r8, rdi', 'rdx, [rsp + 0x30]', 'rcx, rbx']:
                raise SystemExit(f'has_communications: unexpected argument set-up {setup}')
            return start, relation, bit
    raise SystemExit('has_communications: the relation call and its bit test were not found')


def relation_facts(binary, rva):
    """The relation routine only reads: no store except to its out argument (rdx on entry, kept in rdi)."""
    start, size = routine_of(binary, rva)
    for x in decode(binary, start, size):
        if x.mnemonic in ('mov', 'add', 'sub', 'or', 'and', 'xor', 'inc', 'dec') and x.operands and mem(x.operands[0]):
            base = x.operands[0].mem.base
            if base not in (capstone.x86.X86_REG_RDX, capstone.x86.X86_REG_RDI, capstone.x86.X86_REG_RSP):
                raise SystemExit(f'{x.address:#x}: the relation routine writes memory: {x.mnemonic} {x.op_str}')
    slow = [t for k, _, t in externals(binary, binary.read(start, size), start) if k == 'call']
    if len(slow) != 1:
        raise SystemExit('relation routine: expected exactly one direct call (the diplomacy store lookup)')
    lookup_start, lookup_size = routine_of(binary, slow[0])
    for x in decode(binary, lookup_start, lookup_size):
        if x.mnemonic == 'mov' and mem(x.operands[0]) and x.operands[0].mem.base != capstone.x86.X86_REG_RSP:
            raise SystemExit(f'{x.address:#x}: the diplomacy lookup writes memory')
    return slow[0]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', required=True)
    parser.add_argument('--expected-sha256')
    parser.add_argument('--manifest', type=Path, help='reviewed manifest (its weekly_ai.planner is read)')
    parser.add_argument('--fixture', type=Path, help='reviewed manifest; check it and write the test fixture')
    parser.add_argument('--output', required=True, type=Path)
    args = parser.parse_args()
    manifest_path = args.fixture or args.manifest
    if not manifest_path:
        parser.error('supply --manifest or --fixture')
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    try:
        binary = Binary(args.exe, expected_sha256=args.expected_sha256 or manifest['executable']['sha256'])
    except ValueError as error:
        raise SystemExit(str(error))
    weekly = manifest['weekly_ai']
    planner_rva, planner_size = int(weekly['planner']['rva'], 16), weekly['planner']['size']
    if hashlib.sha256(binary.read(planner_rva, planner_size)).hexdigest() != weekly['planner']['sha256']:
        raise SystemExit('planner bytes differ from the reviewed manifest')
    found, daily_slot = counters(binary, planner_rva, planner_size)
    evaluator, relation, bit = contact(binary)
    lookup = relation_facts(binary, relation)
    report = dict(
        planner_counters=[dict(period=p, offset=hex(c['offset']), reset=c['reset'], slot=hex(c['slot']),
                               block=hex(c['first'])) for (p, _), c in zip(PERIODS, found)],
        daily_slot=hex(daily_slot),
        has_communications=routine_record(binary, evaluator),
        relation_flags=routine_record(binary, relation),
        relation_lookup=routine_record(binary, lookup),
        communications_bit=bit)
    if args.fixture:
        reviewed = weekly
        wanted = dict(counters=[dict(offset=c['offset'], reset=c['reset'], slot=c['slot']) for c in report['planner_counters']],
                      relation=report['relation_flags'], evaluator=report['has_communications'],
                      lookup=report['relation_lookup'], bit=bit)
        bare = lambda r: {k: v for k, v in (r or {}).items() if k != 'note'}
        got = dict(counters=reviewed.get('planner_counters'), relation=bare(reviewed.get('relation_flags')),
                   evaluator=bare(reviewed.get('has_communications')), lookup=bare(reviewed.get('relation_lookup')),
                   bit=reviewed.get('communications_bit'))
        for key in wanted:
            if wanted[key] != got[key]:
                raise SystemExit(f'weekly_ai.{key}: the manifest differs from the instructions')
        data = bytearray(b'SMTCAD01')
        for record in (weekly['planner'], report['relation_flags'], report['relation_lookup']):
            rva, size = int(record['rva'], 16), record['size']
            code = binary.read(rva, size)
            data += struct.pack('<III', rva, size, 0) + code
        args.output.mkdir(parents=True, exist_ok=True)
        (args.output / 'ai_cadence.bin').write_bytes(bytes(data))
        (args.output / 'ai_cadence_fixture.json').write_text(json.dumps(
            dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False, fixture='ai_cadence.bin',
                 sha256=hashlib.sha256(data).hexdigest(), routines=3), indent=2) + '\n', encoding='utf-8', newline='\n')
        print('Wrote ai_cadence.bin with 3 routines; game was not launched')
        return
    report = dict(executable_sha256=binary.sha256, game_launched=False, status='discovery report, not a manifest', **report)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'3 counters, communications bit {bit}; wrote {args.output}')


if __name__ == '__main__':
    main()
