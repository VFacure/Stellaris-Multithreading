"""Discovery report and test fixture for feature strike_craft_skip. Static only; the game is never launched.

    python tools/strike_craft_skip.py --exe <stellaris.exe> --expected-sha256 <hash> --output <report.json>
    python tools/strike_craft_skip.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json
                                      --output research/private/<id>

The strike craft manager's serial loop looks each craft up, tests its dead and returned flags, and calls the per-craft
update (tools/strike_craft_speed.py finds both routines). After the top speed, the update stores the craft's new speed
(one step of acceleration, at most the top speed) and then returns, having written nothing else, in three cases: the
craft's target is not valid, the craft is still below its top speed, or the target is out of range. The workers decide
which case holds for every craft beside its speed, and a run at the loop's head skips such a craft: its lookup, its
flag tests and the update (src/strike_craft_speed.hpp, strike_craft_skip).

Rules, checked on the executable:

- The manager and the update are the ones tools/strike_craft_speed.py proves; their shapes fix every instruction of the
  update's path from the speed's first use to the hit run. REVIEWED_LINES names the lines the feature replicates.
- The two callees on that path: the target lookup (the update calls it at +0x391 and +0x3af) and the distance (+0x48f).
  Each has a reviewed shape (LOOKUP_SHAPE, DISTANCE_SHAPE) and writes no memory but what WRITES allows: the lookup none,
  the distance its result through its second argument and the home slots of the registers it saves. The lookup's first
  global is the update's null target (+0x3b9).
- The head run `mov rax,[rbp+0x10] ; mov edx,[r12+rax] ; mov eax,edx ; and eax,0xffffff` at the loop's head is whole
  instructions, 5 to 16 bytes, does not move rsp, and no branch of the manager lands inside it. It resumes at the next
  instruction; a skipped craft resumes at the loop's step, `dec esi`.

The fixture strike_craft_skip.bin holds the lookup and the distance.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

import capstone
from capstone import x86

from binary_query import Binary
import strike_craft_speed as speed

LOOKUP_SHAPE = '050f6ed42e4d2ac9'
DISTANCE_SHAPE = '3c827cca07c73070'
LOOKUP_SIZE, DISTANCE_SIZE = 0xe6, 0x122
LOOKUP_CALLS = (0x391, 0x3af)        # the update's calls to the lookup
DISTANCE_CALL = 0x48f                # the update's call to the distance
NULL_TARGET_LOAD = 0x3b9             # the update's load of the null target
HEAD_RUN = (0x75, 15)
HEAD_POINTS = dict(head_resume=0x84, next_craft=0x27b)
# Memory each callee may write, as (base register, displacement range): the distance saves rbx, rbp, rsi and rdi in
# its caller's home slots and stores its result through rbx, which holds its second argument.
WRITES = dict(lookup=(), distance=(('rsp', 8, 0x20), ('rbx', 0, 0)))

# The lines the decision in src/strike_craft_speed.cpp replicates: (routine, offset, normalized instruction).
REVIEWED_LINES = (
    ('manager', 0x70, 'test rdi, rdi'), ('manager', 0x75, 'mov rax, qword ptr [rbp + 0x10]'),
    ('manager', 0x79, 'mov edx, dword ptr [r12 + rax]'), ('manager', 0x7d, 'mov eax, edx'),
    ('manager', 0x7f, 'and eax, 0xffffff'), ('manager', 0x84, 'cmp eax, dword ptr [rdi + 0x20]'),
    ('manager', 0x27b, 'dec esi'), ('manager', 0x27d, 'mov dword ptr [rsp + 0x70], esi'),
    ('manager', 0x281, 'sub r12, 4'), ('manager', 0x287, 'jns +0x70'),
    ('manager', 0x15c, 'mov rdi, qword ptr [G2]'),
    # The speed's first use: the new speed is one step of acceleration, at most the top speed (rbx).
    ('update', 0x35c, 'mov rcx, qword ptr [rsi + 0x80]'), ('update', 0x363, 'mov rax, rbx'),
    ('update', 0x366, 'add rcx, 0x2710'), ('update', 0x36d, 'cmp rcx, rbx'), ('update', 0x370, 'cmovl rax, rcx'),
    ('update', 0x374, 'mov qword ptr [rsi + 0x80], rax'),
    # The target: kind 3 or id -1 is the null target; otherwise the lookup, valid or the null target.
    ('update', 0x37b, 'mov ecx, dword ptr [rsi + 0x98]'), ('update', 0x381, 'cmp ecx, 3'),
    ('update', 0x386, 'mov edx, dword ptr [rsi + 0x9c]'), ('update', 0x38c, 'cmp edx, r14d'),
    ('update', 0x391, 'call EXTE5'), ('update', 0x39c, 'call qword ptr [rdx + 0x78]'),
    ('update', 0x3af, 'call EXTE5'), ('update', 0x3b9, 'mov rdi, qword ptr [G6]'),
    ('update', 0x3c6, 'call qword ptr [rax + 0x78]'), ('update', 0x3cb, 'je +0x8c0'),
    # Still below the top speed: return.
    ('update', 0x3d1, 'cmp qword ptr [rsi + 0x80], rbx'), ('update', 0x3d8, 'jl +0x8c0'),
    # The range, squared in fixed point, against the distance to the target's position.
    ('update', 0x3de, 'mov rax, qword ptr [rsi + 0x130]'), ('update', 0x3ef, 'mov r9, qword ptr [rax + 0x1198]'),
    ('update', 0x466, 'call qword ptr [rax + 8]'), ('update', 0x469, 'mov rcx, qword ptr [rsi + 0x38]'),
    ('update', 0x470, 'sub rcx, qword ptr [rax + 0x10]'), ('update', 0x474, 'mov rax, qword ptr [rsi + 0x30]'),
    ('update', 0x478, 'sub rax, qword ptr [rdx + 8]'), ('update', 0x48f, 'call EXTE7'),
    ('update', 0x494, 'cmp qword ptr [rbp + 0x50], rbx'), ('update', 0x498, 'jge +0x8c0'),
    ('update', 0x8c0, 'mov r13, qword ptr [rsp + 0x168]'),
)
REGISTERS = dict(rsp=x86.X86_REG_RSP, rbx=x86.X86_REG_RBX)


def memory_writes(binary, rva, size):
    """(register name, displacement) of every memory operand the routine writes; SystemExit on one it cannot name."""
    cs = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    cs.detail = True
    names = {v: k for k, v in REGISTERS.items()}
    found = []
    for i in cs.disasm(binary.read(rva, size), rva):
        if i.mnemonic in ('push', 'call'):
            raise SystemExit(f'{rva:#x}: the routine pushes or calls at {i.address:#x}')
        for op in i.operands:
            if op.type == capstone.CS_OP_MEM and op.access & capstone.CS_AC_WRITE:
                if op.mem.index or op.mem.base not in names:
                    raise SystemExit(f'{rva:#x}: a write through an unreviewed register at {i.address:#x}')
                found.append((names[op.mem.base], op.mem.disp))
    return found


def check_writes(binary, name, rva, size):
    allowed = WRITES[name]
    for base, disp in memory_writes(binary, rva, size):
        if not any(base == b and lo <= disp <= hi for b, lo, hi in allowed):
            raise SystemExit(f'{name}: writes [{base} + {disp:#x}], which the review does not allow')


def call_target(binary, at):
    ins = next(binary.cs.disasm(binary.read(at, 5), at))
    if ins.mnemonic != 'call' or ins.operands[0].type != capstone.CS_OP_IMM:
        raise SystemExit(f'{at:#x}: not a direct call')
    return ins.operands[0].imm


def main_discovery(binary):
    pilot = speed.main_discovery(binary)
    update, manager = int(pilot['update']['rva'], 16), int(pilot['manager']['rva'], 16)
    ulines, unames, _ = speed.normalized(binary, update, update + pilot['update']['size'])
    mlines, mnames, mins = speed.normalized(binary, manager, manager + pilot['manager']['size'])
    for routine, offset, expected in REVIEWED_LINES:
        got = (mlines if routine == 'manager' else ulines).get(offset)
        if got != expected:
            raise SystemExit(f'{routine}+{offset:#x}: reviewed `{expected}`, found `{got}`')
    lookups = {call_target(binary, update + k) for k in LOOKUP_CALLS}
    if len(lookups) != 1:
        raise SystemExit('the update calls two different lookups')
    lookup, distance = lookups.pop(), call_target(binary, update + DISTANCE_CALL)
    null_target = unames['G6']
    result = dict(manager=pilot['manager'], shape=dict(lookup=LOOKUP_SHAPE, distance=DISTANCE_SHAPE),
                  null_target_global=hex(null_target))
    for name, rva, size, expected in (('lookup', lookup, LOOKUP_SIZE, LOOKUP_SHAPE),
                                      ('distance', distance, DISTANCE_SIZE, DISTANCE_SHAPE)):
        lines, names, _ = speed.normalized(binary, rva, rva + size)
        if speed.shape(lines)[:16] != expected:
            raise SystemExit(f'{name}: its instructions do not have the reviewed shape; review tools/strike_craft_skip.py')
        if name == 'lookup' and names['G0'] != null_target:
            raise SystemExit('lookup: its first global is not the update\'s null target')
        check_writes(binary, name, rva, size)
        result[name] = speed.describe(binary, rva, size)
    offset, length = HEAD_RUN
    speed.check_run('manager.head', manager, mlines, mins, offset, length)
    result['head'] = dict(site=hex(manager + offset), length=length, original=binary.read(manager + offset, length).hex())
    for key, at in HEAD_POINTS.items():
        if at not in mlines:
            raise SystemExit(f'manager.{key}: +{at:#x} is not an instruction')
        result[key] = hex(manager + at)
    return result


KIND_CODES = dict(call=0, jump=1, rip=2, gs=3)
FIXTURE_ROUTINES = ('lookup', 'distance')
REVIEWED_KEYS = ('manager', 'shape', 'null_target_global', 'head', *HEAD_POINTS)


def fixture(binary, manifest_path, output):
    """strike_craft_skip.bin: b'SMTSKP01'; the routine count; per routine (lookup, distance): rva, size, bytes, the
    external count, then per external its kind (0 call, 1 jump, 2 rip, 3 gs), offset and target."""
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    reviewed = manifest['strike_craft_skip']
    found = main_discovery(binary)
    for key in REVIEWED_KEYS + FIXTURE_ROUTINES:
        if reviewed[key] != found[key]:
            raise SystemExit(f'strike_craft_skip.{key}: the reviewed manifest says {reviewed[key]}, the code {found[key]}')
    data = bytearray(b'SMTSKP01' + struct.pack('<I', len(FIXTURE_ROUTINES)))
    for name in FIXTURE_ROUTINES:
        r = reviewed[name]
        rva, size = int(r['rva'], 16), r['size']
        data += struct.pack('<QI', rva, size) + binary.read(rva, size) + struct.pack('<I', len(r['externals']))
        for e in r['externals']:
            data += struct.pack('<IIQ', KIND_CODES[e['kind']], int(e['offset'], 16), int(e['target'], 16))
    output.mkdir(parents=True, exist_ok=True)
    (output / 'strike_craft_skip.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='strike_craft_skip.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'strike_craft_skip_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print('Wrote strike_craft_skip.bin; game was not launched')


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
    report = dict(executable_sha256=binary.sha256, game_launched=False, status='discovery report, not a manifest',
                  strike_craft_skip=main_discovery(binary))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    s = report['strike_craft_skip']
    print(f'lookup {s["lookup"]["rva"]}, distance {s["distance"]["rva"]}, head {s["head"]["site"]}; wrote {args.output}')


if __name__ == '__main__':
    main()
