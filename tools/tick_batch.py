"""Discovery report and test fixture for feature tick_batch (bit 2^28). Static only; the game is never launched.

    python tools/tick_batch.py --exe <stellaris.exe> --expected-sha256 <hash> --output <report.json>
    python tools/tick_batch.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json
                               --output research/private/<id>

The idea is adopted from stellaris-engine-fixes by Anodarai (MIT, https://github.com/Anodarai/stellaris-engine-fixes,
`batch_ticks`). The rules below are this project's own, checked on the executable by decoding instructions:

- CheckTick is the routine that computes its tick count as max(min(NUM_COMMANDS_PER_TURN, 10), g_nTicksPerTurn):
  `lea rax, [rip+C] ; lea rdx, [rip+TEN] ; cmp dword [rip+C], 0xa ; cmovl rdx, rax ; mov eax, [rip+T] ;
  lea rcx, [rip+T] ; cmp eax, [rdx] ; cmovl rcx, rdx ; mov r12d, [rcx]`, where the int at TEN is 10.
- In it: the game state global (the first `mov r10, [rip+G]`), the speed index and the turn-time table
  (`movsxd rax, dword [rbp+S] ; lea rcx, [rip+TT] ; movss xmm1, [rcx+rax*4]`), the multiplayer byte
  (`movzx edi, byte [rbp+M]`), and the tick of the day (`mov eax, [r10+K]` right after `lea ecx, [rax+rax*4]`).
- The turn-time table runs to its first 0.0 (the fastest speed), each entry smaller than the one before.
- HandleTurnTick is the routine that calls the micro update (render_cap.py's rule). It increments the same tick field
  (`inc dword [rsi+K]`), takes it modulo 10 (`imul` by 0x66666667, `lea eax, [rdx+rdx*4] ; add eax, eax`), runs the day
  when the remainder is 0, and the AI when `cmp r14d, 4` holds: the AI tick is 4 and the day has 10 ticks.
- Every routine that reads the define is listed; the hook relies on CheckTick being the only one that runs after load.

The fixture tick_batch.bin holds CheckTick and HandleTurnTick with their external references, from the reviewed
manifest only.
"""
import argparse
import hashlib
import json
import re
import struct
from pathlib import Path

import capstone

from binary_query import Binary
from code_patches import external_records, rip_users, routine_of, text_section
from extract_test_kernels import externals
from fleet_kernels import kernel_size
from render_cap import micro_update

FEATURE_BIT = 2**28
BATCH_CMP = re.compile(rb'\x83\x3d....\x0a\x48\x0f\x4c\xd0', re.S)


def describe(binary, rva):
    size = kernel_size(binary, rva)
    code = binary.read(rva, size)
    return dict(rva=hex(rva), size=size, sha256=hashlib.sha256(code).hexdigest(),
                externals=[dict(kind=k, offset=hex(o), target=hex(t)) for k, o, t in externals(binary, code, rva)])


def rip_target(ins):
    for op in ins.operands:
        if op.type == capstone.CS_OP_MEM and op.mem.base == capstone.x86.X86_REG_RIP:
            return ins.address + ins.size + op.mem.disp
    return None


def disp(ins):
    return next(op.mem.disp for op in ins.operands if op.type == capstone.CS_OP_MEM)


def instructions(binary, rva):
    return list(binary.cs.disasm(binary.read(rva, kernel_size(binary, rva)), rva))


def check_tick(binary, text_rva, text):
    found = []
    for m in BATCH_CMP.finditer(text):
        at = text_rva + m.start()
        if not binary.enclosing(at):
            continue
        before = list(binary.cs.disasm(binary.read(at - 14, 14), at - 14))
        after = list(binary.cs.disasm(binary.read(at, 40), at))[:7]
        if len(before) != 2 or len(after) < 7:
            continue
        names = [f'{i.mnemonic} {i.op_str.split(",")[0]}' for i in before + after]
        if names != ['lea rax', 'lea rdx', 'cmp dword ptr [rip + ' + after[0].op_str.split('[rip + ')[1].split(']')[0] + ']',
                     'cmovl rdx', 'mov eax', 'lea rcx', 'cmp eax', 'cmovl rcx', 'mov r12d']:
            continue
        commands, ten = rip_target(before[0]), rip_target(before[1])
        per_turn = rip_target(after[2])
        if rip_target(after[0]) != commands or rip_target(after[3]) != per_turn or \
                struct.unpack('<i', binary.read(ten, 4))[0] != 10:
            continue
        found.append((routine_of(binary, at)[0], commands, per_turn, at))
    if len(found) != 1:
        raise SystemExit(f'CheckTick: {len(found)} batch computations (expected 1)')
    return found[0]


def check_tick_fields(binary, rva):
    code = instructions(binary, rva)
    state = next((rip_target(i) for i in code if i.mnemonic == 'mov' and i.op_str.startswith('r10, qword ptr [rip')), None)
    speed = table = multiplayer = tick = None
    for a, b, c in zip(code, code[1:], code[2:]):
        if a.mnemonic == 'movsxd' and a.op_str.startswith('rax, dword ptr [rbp + ') and b.mnemonic == 'lea' and \
                b.op_str.startswith('rcx, [rip') and c.mnemonic == 'movss' and c.op_str == 'xmm1, dword ptr [rcx + rax*4]':
            speed, table = disp(a), rip_target(b)
        if a.mnemonic == 'lea' and a.op_str == 'ecx, [rax + rax*4]' and b.mnemonic == 'mov' and b.op_str.startswith('eax, dword ptr [r10 + '):
            tick = disp(b)
    multiplayer = next((disp(i) for i in code if i.mnemonic == 'movzx' and i.op_str.startswith('edi, byte ptr [rbp + ')), None)
    if None in (state, speed, table, multiplayer, tick):
        raise SystemExit('CheckTick: a field was not found')
    times = []
    for k in range(16):
        value = struct.unpack('<f', binary.read(table + 4 * k, 4))[0]
        if times and not value < times[-1]:
            raise SystemExit('turn-time table: not decreasing')
        times.append(value)
        if value == 0.0:
            break
    else:
        raise SystemExit('turn-time table: no zero entry')
    return state, speed, table, multiplayer, tick, times


def turn_tick(binary, text_rva, text, tick):
    """The one caller of the micro update that increments the tick field, takes it modulo 10 and compares the
    remainder with the AI tick."""
    tick_update = micro_update(binary, text_rva, text)
    callers = set()
    for i in range(len(text) - 5):
        if text[i] == 0xe8 and text_rva + i + 5 + struct.unpack_from('<i', text, i + 1)[0] == tick_update:
            callers.add(routine_of(binary, text_rva + i)[0])
    found = []
    for rva in sorted(callers):
        code = instructions(binary, rva)
        ops = [(i.mnemonic, i.op_str) for i in code]
        if ('inc', f'dword ptr [rsi + {tick:#x}]') not in ops and ('inc', f'dword ptr [rsi + {tick}]') not in ops:
            continue
        if ('mov', 'eax, 0x66666667') not in ops or ('lea', 'eax, [rdx + rdx*4]') not in ops or ('add', 'eax, eax') not in ops:
            continue
        ai = [i for i in code if i.mnemonic == 'cmp' and i.op_str.startswith('r14d, ')]
        if len(ai) == 1:
            found.append((rva, int(ai[0].op_str.split(', ')[1], 0), 10, hex(ai[0].address)))
    if len(found) != 1:
        raise SystemExit(f'HandleTurnTick: {len(found)} of {len(callers)} callers of the micro update fit (expected 1)')
    return found[0]


def fixture(binary, manifest_path, output):
    """tick_batch.bin: b'SMTTKB01'; per routine (check_tick, turn_tick): size, external count, the bytes, then
    (kind, offset, displacement offset, target) per external."""
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    data = bytearray(b'SMTTKB01')
    for name in ('check_tick', 'turn_tick'):
        routine = manifest['tick_batch'][name]
        rva, size = int(routine['rva'], 16), routine['size']
        code = binary.read(rva, size)
        if len(code) != size or hashlib.sha256(code).hexdigest() != routine['sha256']:
            raise SystemExit(f'{name}: bytes differ from the reviewed manifest')
        if externals(binary, code, rva) != [(e['kind'], int(e['offset'], 16), int(e['target'], 16)) for e in routine['externals']]:
            raise SystemExit(f'{name}: external references differ from the manifest')
        records = external_records(binary, code, rva)
        data += struct.pack('<II', size, len(records)) + code
        for kind, offset, disp_at, target in records:
            data += struct.pack('<IIIQ', kind, offset, disp_at, target)
    output.mkdir(parents=True, exist_ok=True)
    (output / 'tick_batch.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='tick_batch.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'tick_batch_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print('Wrote tick_batch.bin; game was not launched')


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
    tick_rva, commands, per_turn, batch_at = check_tick(binary, text_rva, text)
    state, speed, table, multiplayer, tick, times = check_tick_fields(binary, tick_rva)
    turn, ai_tick, day_ticks, ai_at = turn_tick(binary, text_rva, text, tick)
    readers = sorted({hex(routine_of(binary, r)[0]) if binary.enclosing(r) else 'outside any unwind entry'
                      for r, _, _ in rip_users(binary, text_rva, text, commands)})
    report = dict(executable_sha256=binary.sha256, game_launched=False, status='discovery report, not a manifest',
                  tick_batch=dict(check_tick=describe(binary, tick_rva), turn_tick=describe(binary, turn),
                                  game_state_global_rva=hex(state), state_tick_offset=hex(tick), idler_speed_offset=hex(speed),
                                  idler_multiplayer_offset=hex(multiplayer), turn_times_rva=hex(table), speed_count=len(times),
                                  commands_per_turn_rva=hex(commands), ticks_per_turn_rva=hex(per_turn),
                                  ai_tick=ai_tick, day_ticks=day_ticks,
                                  evidence=dict(batch_computation=hex(batch_at), ai_tick_comparison=ai_at,
                                                turn_times=[round(t, 6) for t in times], define_readers=readers)))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'CheckTick {tick_rva:#x}, HandleTurnTick {turn:#x}; define {commands:#x} read by {readers}; wrote {args.output}')


if __name__ == '__main__':
    main()
