"""Check the game rule and opinion caches of one reviewed build against the executable, and extract the test fixture
(Caspar, features rule_cache and opinion_cache; adopted from stellaris-perf by Yidhar, MIT). Static only; never runs
the game.

    python tools/ai_update_caches.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json
                                     [--output research/private/<id>/ai_update_caches_verification.json]
    python tools/ai_update_caches.py --exe <stellaris.exe> --manifest <manifest.json> --fixture research/private/<id>

The features remember a game rule's answer and a country's opinion of another for the length of one country AI
update (src/ai_update_caches.hpp). This tool checks, from the instructions:

- the game rule evaluator asks the trigger object at `rule_trigger` of the rule, through its virtual at table offset
  `rule_evaluate_slot`, with the routine's second argument, the scope; with a null third argument, the reason, it then
  skips the tooltip and returns that answer; its only other work is behind the script profiler flag
  `script_profiler_flag`;
- the opinion routine hands its first two arguments, the countries, and its third, the reason, to `opinion_core`, and
  returns what that returns; the core answers the value at `opinion_max` when the two countries are the same.

Exit code 0 when every fact holds, 1 with the first that does not. The fixture ai_update_caches.bin holds both
routines, and the country AI update and the scope constructor of the AI weight cache, with their external references.
"""
import argparse
import hashlib
import json
import re
import struct
from pathlib import Path

import capstone

from binary_query import Binary
from code_patches import external_records
from extract_test_kernels import externals

ROUTINES = ('game_rule', 'country_opinion')
# The routines of the AI weight cache the test also runs, in fixture order after ROUTINES.
WINDOW_ROUTINES = ('country_update', 'scope_constructor')


def fail(message):
    raise SystemExit(f'ai_update_caches: {message}')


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


def saved(lines, register, what):
    for line in lines[:24]:
        match = re.fullmatch(rf'mov (r\w+), {register}', line)
        if match:
            return match.group(1)
    fail(f'{what}: argument {register} is not kept')


def rip_target(ins):
    for op in ins.operands:
        if op.type == capstone.CS_OP_MEM and op.mem.base == capstone.x86.X86_REG_RIP:
            return ins.address + ins.size + op.mem.disp
    return None


def check_rule(binary, section, facts):
    rva, code = load_routine(binary, 'game_rule', section['game_rule'])
    listing = list(binary.cs.disasm(code, rva))
    lines = [text(i) for i in listing]
    rule, scope, reason = saved(lines, 'rcx', 'game_rule'), saved(lines, 'rdx', 'game_rule'), saved(lines, 'r8', 'game_rule')
    trigger, slot, flag = number(section, 'rule_trigger'), number(section, 'rule_evaluate_slot'), number(section, 'script_profiler_flag')
    wanted = [f'mov rax, qword ptr [{rule} + {trigger}]', f'mov rdx, {scope}', f'lea rcx, [{rule} + {trigger}]', f'call qword ptr [rax + {slot:#x}]']
    at = next((n for n in range(len(lines) - 3) if lines[n:n + 4] == wanted), None)
    if at is None:
        fail(f'game_rule: the trigger at rule {trigger:#x} is not asked through virtual {slot:#x} with the scope')
    # Everything before the trigger call other than the prologue is behind the profiler flag.
    gate = next((n for n, ins in enumerate(listing[:at]) if ins.mnemonic == 'cmp' and rip_target(ins) == flag), None)
    if gate is None or listing[gate + 1].mnemonic != 'je' or direct_target(listing[gate + 1]) != listing[at].address or \
            any(ins.mnemonic == 'call' for ins in listing[:gate]):
        fail(f'game_rule: the work before the trigger is not behind the script profiler flag {flag:#x}')
    handle = re.fullmatch(r'mov (e\w+), r\w+d', lines[gate - 2] if re.fullmatch(r'mov qword ptr \[.*\], r\w+', lines[gate - 1]) else lines[gate - 1])
    after = at + 4
    if not re.fullmatch(r'movzx (e\w+), al', lines[after]) or lines[after + 1] != f'test {reason}, {reason}' or listing[after + 2].mnemonic != 'je':
        fail('game_rule: the answer is not kept and the reason tested right after the trigger')
    answer = re.fullmatch(r'movzx (e\w+), al', lines[after]).group(1)
    low = {'edi': 'dil', 'esi': 'sil', 'ebx': 'bl', 'ebp': 'bpl'}.get(answer)
    leave = next((n for n, ins in enumerate(listing) if ins.address == direct_target(listing[after + 2])), None)
    tail = lines[leave:] if leave is not None else []
    if low is None or len(tail) < 5 or not re.fullmatch(r'test (r\w+), \1', tail[0]) or not tail[1].startswith('je ') or \
            f'movzx eax, {low}' not in tail or sum(line.startswith('call') for line in tail) != 1 or 'ret ' not in tail:
        fail('game_rule: with a null reason the routine does more than return the trigger\'s answer')
    profile = re.fullmatch(r'test (r\w+), \1', tail[0]).group(1)
    if handle is None or 'r' + handle.group(1)[1:] != profile:
        fail('game_rule: the one call after the trigger is not the profiler\'s, taken only when the flag is set')
    facts.append(f'game_rule: trigger at rule {trigger:#x} through virtual {slot:#x} with the scope; a null reason returns its answer; '
                 f'other work only behind the script profiler flag {flag:#x}')


def check_opinion(binary, section, facts):
    rva, code = load_routine(binary, 'country_opinion', section['country_opinion'])
    listing = list(binary.cs.disasm(code, rva))
    lines = [text(i) for i in listing]
    country, other, reason = saved(lines, 'rcx', 'country_opinion'), saved(lines, 'rdx', 'country_opinion'), saved(lines, 'r8', 'country_opinion')
    core = number(section, 'opinion_core')
    calls = [n for n, ins in enumerate(listing) if ins.mnemonic == 'call' and direct_target(ins) == core]
    if len(calls) != 1:
        fail('country_opinion: it must call the opinion core once')
    arguments = lines[calls[0] - 5:calls[0]]
    if f'mov rcx, {country}' not in arguments or f'mov rdx, {other}' not in arguments or f'mov r9, {reason}' not in arguments:
        fail('country_opinion: the core is not given the two countries and the reason')
    kept = re.fullmatch(r'mov (e\w+), eax', lines[calls[0] + 1])
    if not kept or f'mov eax, {kept.group(1)}' not in lines[calls[0] + 2:] or lines[-1] != 'ret ':
        fail('country_opinion: it does not return the core\'s answer')
    span = binary.enclosing(core)
    if not span or span[0] != core:
        fail('opinion_core is not the start of a routine')
    head = list(binary.cs.disasm(binary.read(core, 0x60), core))
    same = next((n for n, ins in enumerate(head) if text(ins) == 'cmp rcx, rdx'), None)
    if same is None or head[same + 1].mnemonic != 'jne' or not re.fullmatch(r'mov eax, dword ptr \[rip [+-] 0x[0-9a-f]+\]', text(head[same + 2])) or \
            rip_target(head[same + 2]) != number(section, 'opinion_max') or head[same + 3].mnemonic != 'jmp':
        fail('opinion_core: a country\'s opinion of itself is not the value at opinion_max')
    facts.append(f'country_opinion: the two countries and the reason go to the core {core:#x}, whose answer is returned; the core '
                 f'answers the value at {number(section, "opinion_max"):#x} for a country\'s opinion of itself')


def verify(binary, manifest):
    section = manifest['ai_update_caches']
    facts = []
    check_rule(binary, section, facts)
    check_opinion(binary, section, facts)
    return facts


def fixture(binary, manifest, output):
    """ai_update_caches.bin: b'SMTAUC01', a routine count, then per routine: rva, size, external count, the bytes, and
    (kind, offset, displacement offset, target) per external. The routines of ROUTINES, then WINDOW_ROUTINES."""
    routines = [manifest['ai_update_caches'][name] for name in ROUTINES] + [manifest['ai_weight_cache'][name] for name in WINDOW_ROUTINES]
    data = bytearray(b'SMTAUC01' + struct.pack('<I', len(routines)))
    for index, routine in enumerate(routines):
        rva, code = load_routine(binary, f'routine {index}', routine)
        records = external_records(binary, code, rva)
        data += struct.pack('<QII', rva, len(code), len(records)) + code
        for kind, offset, disp, target in records:
            data += struct.pack('<IIIQ', kind, offset, disp, target)
    output.mkdir(parents=True, exist_ok=True)
    (output / 'ai_update_caches.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='ai_update_caches.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'ai_update_caches_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print('Wrote ai_update_caches.bin; game was not launched')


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
    facts = verify(binary, manifest)
    if args.output:
        report = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                      status='passed', facts=facts)
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'ai_update_caches: {len(facts)} facts hold on {manifest["build_id"]}; game was not launched')


if __name__ == '__main__':
    main()
