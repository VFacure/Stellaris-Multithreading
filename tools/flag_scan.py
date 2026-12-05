"""Check the flag container routines of one reviewed build against the executable, and extract the test fixture
(feature flag_simd; adopted from stellaris-perf by Yidhar, MIT). Static only; never runs
the game.

    python tools/flag_scan.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json
                              [--output research/private/<id>/flag_scan_verification.json]
    python tools/flag_scan.py --exe <stellaris.exe> --manifest <manifest.json> --fixture research/private/<id>

The feature answers a has-flag trigger from the container's own id array
(src/flag_scan.hpp). This tool checks, from the instructions:

- the trigger's evaluator takes the engine's dynamic path exactly when the quad word at `trigger_dynamic` is not zero;
  otherwise it reads the flag id, 16 bits, at `trigger_flag`;
- it then gets the container by calling the trigger's virtual at table offset `trigger_get_flags` with its own two
  arguments, reads the count at `flags_count` and the id array at `flags_ids`, compares one 16-bit id per step, and
  answers whether the id was found.

Exit code 0 when every fact holds, 1 with the first that does not. The fixture flag_scan.bin holds the evaluator with
their external references; the test runs them.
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
from code_patches import external_records
from extract_test_kernels import externals

ROUTINES = ('has_flag',)
FIELDS = ('trigger_dynamic', 'trigger_flag', 'trigger_get_flags', 'flags_ids', 'flags_count')
STACK = (x86.X86_REG_RSP, x86.X86_REG_RBP)


def fail(message):
    raise SystemExit(f'flag_scan: {message}')


def number(section, key):
    return int(section[key], 16)


def load_routine(binary, name, routine):
    rva, size = int(routine['rva'], 16), routine['size']
    code = binary.read(rva, size)
    if len(code) != size or hashlib.sha256(code).hexdigest() != routine['sha256']:
        fail(f'{name}: bytes differ from the reviewed manifest')
    if externals(binary, code, rva) != [(e['kind'], int(e['offset'], 16), int(e['target'], 16)) for e in routine['externals']]:
        fail(f'{name}: external references differ from the manifest')
    return rva, code


def text(ins):
    return f'{ins.mnemonic} {ins.op_str}'


def direct_target(ins):
    return ins.operands[0].imm if ins.operands and ins.operands[0].type == capstone.CS_OP_IMM else None


def position(lines, pattern, what, start=0):
    for n in range(start, len(lines)):
        if re.fullmatch(pattern, lines[n]):
            return n
    fail(f'{what}: no instruction matches {pattern}')


def check_has_flag(binary, section, facts):
    rva, code = load_routine(binary, 'has_flag', section['has_flag'])
    listing = list(binary.cs.disasm(code, rva))
    lines = [text(i) for i in listing]
    dynamic, flag, slot = (number(section, key) for key in ('trigger_dynamic', 'trigger_flag', 'trigger_get_flags'))
    ids, count = number(section, 'flags_ids'), number(section, 'flags_count')
    test = position(lines, rf'cmp qword ptr \[rcx \+ {dynamic:#x}\], 0', 'has_flag')
    branch = next((n for n in range(test + 1, len(listing)) if listing[n].mnemonic.startswith('j')), None)
    static = position(lines, rf'movzx (e\w+), word ptr \[rcx \+ {flag:#x}\]', 'has_flag')
    if branch is None or listing[branch].mnemonic != 'je' or direct_target(listing[branch]) != listing[static].address or \
            any(i.mnemonic == 'call' for i in listing[:branch]):
        fail('has_flag: the static path is not taken exactly when the dynamic quad word is zero')
    if not any(i.mnemonic == 'call' for i in listing[branch + 1:static]):
        fail('has_flag: the dynamic path does not resolve the flag with a call')
    register = re.fullmatch(r'movzx (e\w+), word ptr .*', lines[static]).group(1)
    word = {'ebx': 'bx', 'esi': 'si', 'edi': 'di', 'ebp': 'bp'}.get(register)
    if word is None:
        fail('has_flag: the flag id is not kept in a register the virtual call preserves')
    call = position(lines, rf'call qword ptr \[rax \+ {slot:#x}\]', 'has_flag', static)
    before = lines[static + 1:call]
    saved = {m.group(2): m.group(1) for line in lines[:static] for m in [re.fullmatch(r'mov (r\w+), (rcx|rdx)', line)] if m}
    if 'rcx' not in saved or 'rdx' not in saved or f'mov rax, qword ptr [{saved["rcx"]}]' not in before or \
            f'mov rcx, {saved["rcx"]}' not in before or f'mov rdx, {saved["rdx"]}' not in before:
        fail('has_flag: the container is not asked from the trigger\'s own table with the routine\'s two arguments')
    after = lines[call + 1:]
    position(after, rf'movsxd rcx, dword ptr \[rax \+ {count:#x}\]', 'has_flag')
    position(after, rf'mov rax, qword ptr \[rax \+ {ids:#x}\]', 'has_flag')
    position(after, rf'cmp word ptr \[rax\], {word}', 'has_flag')
    position(after, r'add rax, 2', 'has_flag')
    position(after, r'setne al', 'has_flag')
    if any(line.startswith('call') for line in after):
        fail('has_flag: something is called after the container is read')
    facts.append(f'has_flag: dynamic when [{dynamic:#x}] is not zero; else id at {flag:#x}, container from virtual {slot:#x}, '
                 f'count {count:#x}, 16-bit ids at {ids:#x}, one per step')


def verify(binary, section):
    facts = []
    check_has_flag(binary, section, facts)
    return facts


def fixture(binary, manifest, output):
    """flag_scan.bin: b'SMTFLG01', a routine count, then per routine: rva, size, external count, the bytes, and (kind,
    offset, displacement offset, target) per external. The routines in ROUTINES order."""
    section = manifest['flag_scan']
    data = bytearray(b'SMTFLG01' + struct.pack('<I', len(ROUTINES)))
    for name in ROUTINES:
        rva, code = load_routine(binary, name, section[name])
        records = external_records(binary, code, rva)
        data += struct.pack('<QII', rva, len(code), len(records)) + code
        for kind, offset, disp, target in records:
            data += struct.pack('<IIIQ', kind, offset, disp, target)
    output.mkdir(parents=True, exist_ok=True)
    (output / 'flag_scan.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='flag_scan.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'flag_scan_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print('Wrote flag_scan.bin; game was not launched')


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
    facts = verify(binary, manifest['flag_scan'])
    if args.output:
        report = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                      status='passed', facts=facts)
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'flag_scan: {len(facts)} facts hold on {manifest["build_id"]}; game was not launched')


if __name__ == '__main__':
    main()
