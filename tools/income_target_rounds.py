"""Discovery report and test fixture for feature income_target_rounds (bit 2^30). Static only; the game is never launched.

    python tools/income_target_rounds.py --exe <stellaris.exe> --expected-sha256 <hash> --output <report.json>
    python tools/income_target_rounds.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json
                                         --output research/private/<id>

The idea is adopted from stellaris-engine-fixes by Anodarai (MIT, https://github.com/Anodarai/stellaris-engine-fixes,
`fast_income_target`). CAIEconomicPlan::CalculateIncomeTarget adds the income of the plan's scaling subplans to the
total, round after round, until some resource's total passes the target, with no limit on the rounds. The rules below
are this project's own, checked on the executable:

- The round counter is r13d: the loop ends with `inc r13d ; jmp L`, the only such back jump in .text whose target L
  starts the target check `xor ecx, ecx ; mov r9, [r12]` (the target table is r12) and reads the total table through
  rbx (`mov rax, [rbx]`).
- The scaling call is the first direct call after `xor sil, sil` in the round. Its target is CalcScalingSubplans; the
  hook on it acts only when it returns to that call's next instruction.
- From L to the round's `inc r13d`, no instruction writes rbx, r12 or r13, so the hook reads the caller's total, target
  and round count from those registers and the count it writes back is the one `inc r13d` advances.
- The routine holding the loop calls itself (the subplans' own targets), so the hook keeps one record per loop and
  stack frame.

The fixture income_target_rounds.bin holds CalculateIncomeTarget with its external references, from the reviewed
manifest only.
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
from code_patches import external_records, routine_of, text_section
from extract_test_kernels import externals
from fleet_kernels import kernel_size

FEATURE_BIT = 2**30
ROUND_END = re.compile(rb'\x41\xff\xc5\xe9', re.S)    # inc r13d ; jmp rel32
CHECK_START = b'\x33\xc9\x4d\x8b\x0c\x24'              # xor ecx, ecx ; mov r9, [r12]
TOTAL_READ = b'\x48\x8b\x03'                           # mov rax, [rbx]
CLEAR_FLAG = b'\x40\x32\xf6'                           # xor sil, sil
GUARDED = {x86.X86_REG_RBX, x86.X86_REG_EBX, x86.X86_REG_R12, x86.X86_REG_R12D, x86.X86_REG_R13, x86.X86_REG_R13D}


def describe(binary, rva):
    size = kernel_size(binary, rva)
    code = binary.read(rva, size)
    return dict(rva=hex(rva), size=size, sha256=hashlib.sha256(code).hexdigest(),
                externals=[dict(kind=k, offset=hex(o), target=hex(t)) for k, o, t in externals(binary, code, rva)])


def loops(binary, text_rva, text):
    found = []
    for m in ROUND_END.finditer(text):
        end = text_rva + m.start()
        start = end + 8 + struct.unpack_from('<i', text, m.start() + 4)[0]
        if start < end and binary.read(start, len(CHECK_START)) == CHECK_START:
            found.append((start, end))
    return found


def round_facts(binary, start, end):
    """The scaling call site and its target; refuses a round that writes rbx, r12 or r13 before its inc r13d."""
    body = binary.read(start, end - start)
    if TOTAL_READ not in body[:0x40]:
        raise SystemExit(f'loop {start:#x}: the check does not read the total through rbx')
    clear = body.find(CLEAR_FLAG)
    if clear < 0:
        raise SystemExit(f'loop {start:#x}: no xor sil, sil')
    site = target = None
    for ins in binary.cs.disasm(body, start):
        _, written = ins.regs_access()
        if set(written) & GUARDED:
            raise SystemExit(f'loop {start:#x}: {ins.mnemonic} {ins.op_str} at {ins.address:#x} writes rbx, r12 or r13')
        if site is None and ins.address >= start + clear and ins.mnemonic == 'call' and \
                ins.operands[0].type == capstone.CS_OP_IMM:
            site, target = ins.address, ins.operands[0].imm
    if site is None:
        raise SystemExit(f'loop {start:#x}: no direct call after xor sil, sil')
    return site, target


def fixture(binary, manifest_path, output):
    """income_target_rounds.bin: b'SMTITR01'; size, external count, the bytes, then (kind, offset, displacement
    offset, target) per external of CalculateIncomeTarget."""
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    routine = manifest['income_target_rounds']['calculate']
    rva, size = int(routine['rva'], 16), routine['size']
    code = binary.read(rva, size)
    if len(code) != size or hashlib.sha256(code).hexdigest() != routine['sha256']:
        raise SystemExit('calculate: bytes differ from the reviewed manifest')
    if externals(binary, code, rva) != [(e['kind'], int(e['offset'], 16), int(e['target'], 16)) for e in routine['externals']]:
        raise SystemExit('calculate: external references differ from the manifest')
    records = external_records(binary, code, rva)
    data = bytearray(b'SMTITR01') + struct.pack('<II', size, len(records)) + code
    for kind, offset, disp, target in records:
        data += struct.pack('<IIIQ', kind, offset, disp, target)
    output.mkdir(parents=True, exist_ok=True)
    (output / 'income_target_rounds.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='income_target_rounds.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'income_target_rounds_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print('Wrote income_target_rounds.bin; game was not launched')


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
    text_rva, text = text_section(binary)
    found = loops(binary, text_rva, text)
    if len(found) != 1:
        raise SystemExit(f'{len(found)} income target loops (expected 1)')
    start, end = found[0]
    site, scaling = round_facts(binary, start, end)
    calculate, size = routine_of(binary, start)
    code = binary.read(calculate, size)
    recursive = [i.address for i in binary.cs.disasm(code, calculate)
                 if i.mnemonic == 'call' and i.operands[0].type == capstone.CS_OP_IMM and i.operands[0].imm == calculate]
    if not recursive:
        raise SystemExit(f'CalculateIncomeTarget {calculate:#x}: does not call itself')
    if not calculate < site < end < calculate + size:
        raise SystemExit('the loop lies outside its routine')
    report = dict(executable_sha256=binary.sha256, game_launched=False, status='discovery report, not a manifest',
                  income_target_rounds=dict(calculate=describe(binary, calculate), scaling=describe(binary, scaling),
                                            return_site=hex(site + 5),
                                            evidence=dict(loop_start=hex(start), round_end=hex(end), scaling_call=hex(site),
                                                          recursive_calls=[hex(r) for r in recursive])))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'CalculateIncomeTarget {calculate:#x}: loop {start:#x}..{end:#x}, CalcScalingSubplans {scaling:#x} called at '
          f'{site:#x}, returns to {site + 5:#x}; wrote {args.output}')


if __name__ == '__main__':
    main()
