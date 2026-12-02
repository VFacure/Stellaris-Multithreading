"""Discovery report and test fixture for the feature fleet_hibernate. Static only; the game is never launched.

    python tools/fleet_hibernate.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json --output <report.json>
    python tools/fleet_hibernate.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json
                                    --output research/private/<id>

Idle AI fleets sleep (research/Fleet Plan 1.3.md, F2). A sleeping ship skips two per-ship daily routines on the off
days of its owner's week and runs them on the owner's weekday, the day the weekly AI plans. Rules, checked on the
executable, on top of the reviewed ship_daily section (tools/ship_daily.py), whose fields the gate reuses:

- The daily self-update (ship_daily.update) is called from task 101's kernel, and the kernel does not read the
  routine's result: no instruction after the call reads rax/eax/al before writing it.
- The repair core (ship_daily.evidence.repair) has exactly one direct caller: the serial per-ship update, which the
  daily update loop calls for every ship. The return address after that call is where the hook acts, and the caller
  does not read the result either.
- Fleet movement (task 109's per-fleet routine) returns at once when a bit of the fleet's flag word is clear: the
  engine's own "nothing to move" test. The flag word's offset and the bit are read from
  `mov rdx, [rbx + 8]; mov ecx, [rdx + FLAGS]; mov eax, ecx; shr eax, BIT; test al, 1; je <exit>`.

The fixture fleet_hibernate.bin holds the three hash-checked routines (the daily update, the serial update and the
repair core) and their external references, from the reviewed manifest only.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

from binary_query import Binary
from code_patches import external_records, text_section
from fleet_kernels import kernel_size
import ship_daily
from ship_daily import body, routine_record, routine_size, text

ROUTINES = ('update', 'serial_update', 'repair')
RESULT_REGS = ('rax', 'eax', 'ax', 'al')


def result_ignored(code, index):
    """True when nothing after the call at code[index] reads the result register before writing it, up to the next
    call, jump or return."""
    for ins in code[index + 1:index + 24]:
        ops = ins.op_str.replace(' ', '')
        if ins.mnemonic in ('call', 'ret') or ins.mnemonic.startswith('j'):
            return True
        parts = ops.split(',', 1)
        sources = parts[1] if len(parts) > 1 else (parts[0] if ins.mnemonic in ('test', 'cmp', 'push') else '')
        if ins.mnemonic in ('test', 'cmp'):
            sources = ops
        if any(reg in sources.replace('[', ',').replace(']', ',').replace('+', ',').split(',') for reg in RESULT_REGS):
            return False
        dest = parts[0]
        if dest in ('rax', 'eax') and ins.mnemonic in ('mov', 'lea', 'movzx', 'movsxd', 'xor'):
            return True
    return True


def direct_callers(text_rva, text_code, target):
    """Every e8 rel32 call in .text whose target is `target`: the call addresses."""
    found = []
    pos = text_code.find(b'\xe8')
    while pos >= 0:
        if pos + 5 <= len(text_code):
            rel = int.from_bytes(text_code[pos + 1:pos + 5], 'little', signed=True)
            if text_rva + pos + 5 + rel == target:
                found.append(text_rva + pos)
        pos = text_code.find(b'\xe8', pos + 1)
    return found


def call_in(binary, routine, size, call_rva):
    code = body(binary, routine, size)
    for i, ins in enumerate(code):
        if ins.address == call_rva and ins.mnemonic == 'call':
            return code, i
    raise SystemExit(f'{call_rva:#x}: not a decoded call inside {routine:#x}')


def update_call(binary, kernel, update):
    code = body(binary, kernel, kernel_size(binary, kernel))
    calls = [i for i, ins in enumerate(code) if ins.mnemonic == 'call' and ins.op_str == hex(update)]
    if len(calls) != 1:
        raise SystemExit(f'task 101 kernel {kernel:#x}: expected one call of the update {update:#x}, found {len(calls)}')
    if not result_ignored(code, calls[0]):
        raise SystemExit(f'task 101 kernel {kernel:#x}: the update\'s result is read after the call')
    return code[calls[0]].address


def movement_flag(binary, kernel):
    """Fleet movement's own "nothing to move" exit: (flag offset, bit, per-fleet routine)."""
    calls = [i for i in body(binary, kernel, kernel_size(binary, kernel)) if i.mnemonic == 'call' and i.op_str.startswith('0x')]
    for c in calls:
        target = int(c.op_str, 16)
        if not binary.enclosing(target) or binary.enclosing(target)[0] != target:
            continue
        code = body(binary, target, min(routine_size(binary, target), 0x120))
        for i in range(len(code) - 5):
            a, b, m, s, t, j = (text(x) for x in code[i:i + 6])
            if (a == 'mov rdx, qword ptr [rbx + 8]' and b.startswith('mov ecx, dword ptr [rdx + ') and m == 'mov eax, ecx'
                    and s.startswith('shr eax, ') and t == 'test al, 1' and j.startswith('je ')):
                return int(b.split('+ ')[1].rstrip(']'), 16), int(s.split(', ')[1], 16), target
    raise SystemExit(f'task 109 kernel {kernel:#x}: no "nothing to move" flag test in its per-fleet routine')


def discover(binary, manifest):
    daily = manifest['ship_daily']
    update = int(daily['update']['rva'], 16)
    kernel = int(daily['evidence']['task_101_kernel'], 16)
    update_site = update_call(binary, kernel, update)
    repair = int(daily['evidence']['repair'], 16)
    text_rva, text_code = text_section(binary)
    callers = direct_callers(text_rva, text_code, repair)
    if len(callers) != 1:
        raise SystemExit(f'repair core {repair:#x}: expected one direct caller, found {[hex(c) for c in callers]}')
    enclosing = binary.enclosing(callers[0])
    serial = enclosing[0]
    serial_size = routine_size(binary, serial)
    code, index = call_in(binary, serial, serial_size, callers[0])
    if not result_ignored(code, index):
        raise SystemExit(f'serial update {serial:#x}: the repair core\'s result is read after the call')
    move_kernel = next(int(t['rva'], 16) for t in manifest['fleet_trace']['targets'] if t['id'] == 109)
    flags, bit, movement = movement_flag(binary, move_kernel)
    return dict(update=routine_record(binary, update, int(daily['update']['size'])),
                serial_update=routine_record(binary, serial, serial_size),
                repair=routine_record(binary, repair, routine_size(binary, repair)),
                repair_return=hex(callers[0] + 5), fleet_flags=hex(flags), fleet_moving_bit=bit,
                evidence=dict(task_101_kernel=hex(kernel), update_call=hex(update_site), task_109_kernel=hex(move_kernel),
                              fleet_movement=hex(movement)))


def fixture(binary, manifest_path, output):
    """fleet_hibernate.bin: b'SMTFHB01'; per routine in ROUTINES order: rva, size, bytes, external count, then per
    external kind (0 call, 1 jump, 2 rip, 3 gs), offset, displacement offset, target."""
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    section = manifest['fleet_hibernate']
    data = bytearray(b'SMTFHB01')
    for name in ROUTINES:
        r = section[name]
        rva, size = int(r['rva'], 16), r['size']
        code = binary.read(rva, size)
        if hashlib.sha256(code).hexdigest() != r['sha256']:
            raise SystemExit(f'{name}: bytes differ from the reviewed manifest')
        records = external_records(binary, code, rva)
        data += struct.pack('<QI', rva, size) + code + struct.pack('<I', len(records))
        for kind, offset, displacement, target in records:
            data += struct.pack('<IIIQ', kind, offset, displacement, target)
    output.mkdir(parents=True, exist_ok=True)
    (output / 'fleet_hibernate.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='fleet_hibernate.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'fleet_hibernate_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print('Wrote fleet_hibernate.bin; game was not launched')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', required=True)
    parser.add_argument('--manifest', type=Path, help='reviewed manifest with the ship_daily section (discovery)')
    parser.add_argument('--fixture', type=Path)
    parser.add_argument('--output', required=True, type=Path)
    args = parser.parse_args()
    source = args.fixture or args.manifest
    if not source:
        parser.error('supply --manifest or --fixture')
    manifest = json.loads(source.read_text(encoding='utf-8'))
    try:
        binary = Binary(args.exe, expected_sha256=manifest['executable']['sha256'])
    except ValueError as error:
        raise SystemExit(str(error))
    if args.fixture:
        fixture(binary, args.fixture, args.output)
        return
    found = discover(binary, manifest)
    if 'fleet_hibernate' in manifest:
        reviewed = {k: v for k, v in manifest['fleet_hibernate'].items() if k not in ('note',)}
        if reviewed != found:
            diff = sorted(k for k in set(reviewed) | set(found) if reviewed.get(k) != found.get(k))
            args.output.parent.mkdir(parents=True, exist_ok=True)
            args.output.write_text(json.dumps(dict(executable_sha256=binary.sha256, game_launched=False,
                                                   status=f'differs from the reviewed manifest in: {diff}',
                                                   fleet_hibernate=found), indent=2) + '\n', encoding='utf-8', newline='\n')
            raise SystemExit(f'the reviewed manifest differs from discovery in: {diff}')
    report = dict(executable_sha256=binary.sha256, game_launched=False, status='discovery report, not a manifest',
                  fleet_hibernate=found)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'update {found["update"]["rva"]}, serial update {found["serial_update"]["rva"]}, repair {found["repair"]["rva"]} '
          f'(return {found["repair_return"]}), fleet flags {found["fleet_flags"]} bit {found["fleet_moving_bit"]}; wrote {args.output}')


if __name__ == '__main__':
    main()
