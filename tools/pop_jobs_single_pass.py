"""Check the pop-job pass pairs of one reviewed build against the executable, and extract the test fixture (Caspar,
feature pop_jobs_single_pass; adopted from stellaris-perf by Yidhar, MIT). Static only; never runs the game.

    python tools/pop_jobs_single_pass.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json
                                         [--output research/private/<id>/pop_jobs_single_pass_verification.json]
    python tools/pop_jobs_single_pass.py --exe <stellaris.exe> --manifest <manifest.json> --fixture research/private/<id>

The feature skips the second of two back-to-back calls of the job routine in the monthly colony update and in its
daily variant (src/pop_jobs_single_pass.hpp). For each of the two callers this tool checks, from its instructions:

- the caller calls the job routine exactly twice, and the reviewed site is the second call, `call_length` bytes long;
- between the two calls nothing else is called, nothing branches away except the caller's own skip of the second
  call, and every store goes to the caller's stack frame (the range argument it rebuilds);
- no instruction after the second call reads the job routine's return value before the caller returns or overwrites
  it, so a skipped call that returns zero changes nothing the caller sees.

Exit code 0 when every fact holds, 1 with the first that does not. The fixture pop_jobs_single_pass.bin holds the
daily caller with its external references; the test runs it.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

import capstone
from capstone import x86

from binary_query import Binary
from code_patches import external_records
from extract_test_kernels import externals

ROUTINES = ('job_routine', 'monthly_update', 'daily_update')
CALLERS = (('monthly_update', 'monthly_second_call'), ('daily_update', 'daily_second_call'))
RETURN_REGISTERS = (x86.X86_REG_RAX, x86.X86_REG_EAX, x86.X86_REG_AX, x86.X86_REG_AL)


def fail(message):
    raise SystemExit(f'pop_jobs_single_pass: {message}')


def load(binary, section):
    codes = {}
    for name in ROUTINES:
        routine = section[name]
        rva, size = int(routine['rva'], 16), routine['size']
        code = binary.read(rva, size)
        if len(code) != size or hashlib.sha256(code).hexdigest() != routine['sha256']:
            fail(f'{name}: bytes differ from the reviewed manifest')
        if externals(binary, code, rva) != [(e['kind'], int(e['offset'], 16), int(e['target'], 16)) for e in routine['externals']]:
            fail(f'{name}: external references differ from the manifest')
        codes[name] = code
    return codes


def verify(binary, section):
    codes = load(binary, section)
    job = int(section['job_routine']['rva'], 16)
    length = section['call_length']
    facts = []
    for name, key in CALLERS:
        start = int(section[name]['rva'], 16)
        site = int(section[key], 16)
        instructions = list(binary.cs.disasm(codes[name], start))
        calls = [i for i in instructions if i.mnemonic == 'call' and i.operands[0].type == capstone.CS_OP_IMM
                 and i.operands[0].imm == job]
        if len(calls) != 2 or calls[1].address != site or calls[1].size != length:
            fail(f'{name}: the site must be the second of exactly two calls of the job routine, {length} bytes long')
        facts.append(f'{name}: two calls of the job routine; the site is the second')
        after_site = site + length
        for ins in instructions:
            if not calls[0].address + calls[0].size <= ins.address < site:
                continue
            if ins.mnemonic == 'call':
                fail(f'{name}: another call sits between the pair at {ins.address:#x}')
            if ins.mnemonic.startswith('j') and ins.operands[0].imm != after_site:
                fail(f'{name}: a branch between the pair leaves it at {ins.address:#x}')
            _, written = ins.regs_access()
            for op in ins.operands:
                if op.type == capstone.CS_OP_MEM and op.access & capstone.CS_AC_WRITE and op.mem.base != x86.X86_REG_RSP:
                    fail(f'{name}: a store between the pair leaves the stack frame at {ins.address:#x}')
        facts.append(f'{name}: between the pair, no call, no branch but the skip, stores to the frame only')
        # After the second call: the return value must be dead. Walk the fall-through path to the first write of rax
        # or the return; a branch ends the walk only when its target is checked the same way (one level is enough here).
        def dead_from(address, depth=0):
            for ins in instructions:
                if ins.address < address:
                    continue
                read, written = ins.regs_access()
                if any(r in RETURN_REGISTERS for r in read):
                    return False
                if any(r in RETURN_REGISTERS for r in written) or ins.mnemonic == 'ret':
                    return True
                if ins.mnemonic == 'call':
                    return True  # a call clobbers rax
                if ins.mnemonic == 'jmp':
                    return ins.operands[0].type == capstone.CS_OP_IMM and depth < 4 and dead_from(ins.operands[0].imm, depth + 1)
                if ins.mnemonic.startswith('j') and not (depth < 4 and dead_from(ins.operands[0].imm, depth + 1)):
                    return False
            return False
        if not dead_from(after_site):
            fail(f'{name}: the job routine\'s return value is read after the second call')
        facts.append(f'{name}: the return value of the second call is never read')
    return facts


def fixture(binary, manifest, output):
    """pop_jobs_single_pass.bin: b'SMTPJP01'; the daily caller: rva, size, external count, the bytes, then
    (kind, offset, displacement offset, target) per external."""
    section = manifest['pop_jobs_pass']
    code = load(binary, section)['daily_update']
    rva = int(section['daily_update']['rva'], 16)
    records = external_records(binary, code, rva)
    data = bytearray(b'SMTPJP01' + struct.pack('<QII', rva, len(code), len(records)) + code)
    for kind, offset, disp, target in records:
        data += struct.pack('<IIIQ', kind, offset, disp, target)
    output.mkdir(parents=True, exist_ok=True)
    (output / 'pop_jobs_single_pass.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='pop_jobs_single_pass.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'pop_jobs_single_pass_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print('Wrote pop_jobs_single_pass.bin; game was not launched')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', required=True)
    parser.add_argument('--manifest', type=Path, required=True)
    parser.add_argument('--fixture', type=Path)
    parser.add_argument('--output', type=Path)
    args = parser.parse_args()
    manifest = json.loads(args.manifest.read_text(encoding='utf-8'))
    try:
        binary = Binary(args.exe, expected_sha256=manifest['executable']['sha256'])
    except ValueError as error:
        raise SystemExit(str(error))
    if args.fixture:
        fixture(binary, manifest, args.fixture)
        return
    facts = verify(binary, manifest['pop_jobs_pass'])
    if args.output:
        report = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                      status='passed', facts=facts)
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'pop_jobs_single_pass: {len(facts)} facts hold on {manifest["build_id"]}; game was not launched')


if __name__ == '__main__':
    main()
