"""The hangar update the per-ship step calls for every hangar, and the capacity it asks, proven from the instructions for
the feature hangar_refill (second mask word). Static only; the game is never launched.

    python tools/hangar_refill.py --exe <stellaris.exe> --expected-sha256 <hash> --output <report.json>
    python tools/hangar_refill.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json --write
    python tools/hangar_refill.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json --output <dir>

What the engine does (4.6.1; research/Offload Framework.md, *Item 7, decoded (run I)*):

- The per-ship step (found as tools/ship_step_skip.py finds it) keeps a context on its stack: the ship at [rsp+0x20],
  its fleet at [rsp+0x28] and the combat byte at [rsp+0x30]. For every hangar of every group (`[group+0x70]`, the count
  at `+0x7c`) it calls the hangar update (HANGAR_CALL) with the hangar and the context's address.
- The hangar update (4.6.1 0x72e280): it finds the hangar's ship, reads the ship's modifier list (the getter at vtable
  `+0x90` of `ship+0x40`), scales the hangar type's refill rate, and, only when the combat byte is set, launches a craft.
  Then it asks the capacity (CAPACITY_CALL) and stores the hangar's stock (`+0x20`), at most the capacity, and its
  launch progress (`+0x28`), at most the type's maximum.
- The capacity (4.6.1 0xbbdf40): the type's base count scaled by two modifiers of the list and two game rules.

Rules, checked on the executable:

- The update and the capacity have the reviewed shapes (every global and callee named by its order of appearance).
- With the combat byte clear (the branch at COMBAT_TEST taken), every instruction the update can reach writes only its
  stack and the hangar's two fields (`[rdi+0x20]`, `[rdi+0x28]`, rdi the hangar from the prologue on and never written
  again), reads the hangar only below HANGAR_SIZE, reads nothing of the context but its combat byte, and calls only the
  modifier getter and the capacity. So the update run on a copy of the hangar's first HANGAR_SIZE bytes, with a
  context whose combat byte is clear, stores in the copy what it would store in the hangar.
- The capacity writes only its stack and calls nothing.
- The step's context and hangar loop are the reviewed lines (REVIEWED_LINES).

The fixture hangar_refill.bin holds the micro update, the step, the update and the capacity, each with its externals.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

import capstone
from capstone import x86

from binary_query import Binary
import ship_step_skip as sss
from ship_step_skip import callee_at, extent
from strike_craft_speed import describe, normalized, shape

SECTION = 'hangar_refill'
UPDATE_SHAPE = '78796acbc2f677471a29aaadd00bdcfc678f7d067ea3285c911a20dd828240a7'
CAPACITY_SHAPE = 'cea94f8190693e070d84ea9c3efdb583d937f453a9e1e11f67d8e4ba5a968350'
HANGAR_CALL = 0x23f                 # in the step
CAPACITY_CALL = 0x34c               # in the update
COMBAT_TEST = 0x271                 # `je` taken when the combat byte is clear
GETTER_CALL = 0x67                  # `call qword ptr [rax + 0x90]`
HANGAR_SAVE = 0x21                  # `mov rdi, rcx`: the hangar from here on
HANGAR_SIZE = 0x30
HANGAR_WRITES = {0x20, 0x28}

REVIEWED_LINES = (
    # The step's context: the ship, its fleet, the combat byte; the hangar loop and the call.
    ('step', 0x12, 'mov qword ptr [rsp + 0x20], rcx'), ('step', 0x50, 'mov qword ptr [rsp + 0x28], rdx'),
    ('step', 0x7a, 'mov byte ptr [rsp + 0x30], al'), ('step', 0x227, 'movsxd rdi, dword ptr [r14 + 0x7c]'),
    ('step', 0x232, 'mov rcx, qword ptr [r14 + 0x70]'), ('step', 0x236, 'lea rdx, [rsp + 0x20]'),
    ('step', 0x23b, 'mov rcx, qword ptr [rcx + rbx*8]'),
    # The update: its arguments, the combat test, the getter, the capacity, the two stores.
    ('update', 0x1e, 'mov r14, rdx'), ('update', 0x21, 'mov rdi, rcx'), ('update', 0x29, 'mov rax, qword ptr [rcx + 0x18]'),
    ('update', 0x67, 'call qword ptr [rax + 0x90]'), ('update', 0x6d, 'mov r15, qword ptr [rdi + 8]'),
    ('update', 0x26c, 'cmp byte ptr [r14 + 0x10], 0'), ('update', 0x271, 'je +0x33f'),
    ('update', 0x37d, 'mov qword ptr [rdi + 0x20], rdx'), ('update', 0x3a5, 'mov qword ptr [rdi + 0x28], rax'),
)


def writes(i):
    return [op for op in i.operands if op.type == capstone.CS_OP_MEM and op.access & capstone.CS_AC_WRITE]


def walk(begin, ins, forced):
    by_offset = {i.address - begin: i for i in ins}
    reached, todo = set(), [0]
    while todo:
        offset = todo.pop()
        if offset in reached:
            continue
        if offset not in by_offset:
            raise SystemExit(f'+{offset:#x} is reached but is not an instruction')
        reached.add(offset)
        i = by_offset[offset]
        if i.mnemonic in ('ret', 'int3'):
            continue
        after = offset + i.size
        if i.mnemonic.startswith('j'):
            op = i.operands[0]
            if op.type != capstone.CS_OP_IMM:
                raise SystemExit(f'+{offset:#x}: an indirect jump the proof cannot follow')
            take = forced.get(offset)
            if take is not False and by_offset.get(op.imm - begin) is not None:
                todo.append(op.imm - begin)
            if i.mnemonic != 'jmp' and take is not True:
                todo.append(after)
            continue
        todo.append(after)
    return reached, by_offset


def name(binary, reg):
    return binary.cs.reg_name(reg) if reg != x86.X86_REG_INVALID else None


def prove_update(binary, update, ins):
    reached, by_offset = walk(update, ins, {COMBAT_TEST: True})
    calls = set()
    for offset in sorted(reached):
        i = by_offset[offset]
        if i.mnemonic == 'call':
            calls.add(offset)
        regs_read, regs_written = i.regs_access()
        if offset > HANGAR_SAVE and i.mnemonic != 'pop' and any(binary.cs.reg_name(r) in ('rdi', 'edi') for r in regs_written):
            raise SystemExit(f'update+{offset:#x}: rdi, the hangar, changes')
        for op in i.operands:
            if op.type != capstone.CS_OP_MEM:
                continue
            base, index, disp = name(binary, op.mem.base), name(binary, op.mem.index), op.mem.disp
            hangar = base == 'rdi' and offset > HANGAR_SAVE or base == 'rcx' and offset < HANGAR_SAVE
            if op.access & capstone.CS_AC_WRITE:
                if base == 'rsp' or (hangar and index is None and disp in HANGAR_WRITES):
                    continue
                raise SystemExit(f'update+{offset:#x}: a write outside the stack and the hangar\'s two fields')
            if hangar and (index is not None or not 0 <= disp < HANGAR_SIZE):
                raise SystemExit(f'update+{offset:#x}: a read of the hangar past {HANGAR_SIZE:#x}')
            if base == 'r14' and disp != 0x10:
                raise SystemExit(f'update+{offset:#x}: a read of the context other than its combat byte')
    if calls != {GETTER_CALL, CAPACITY_CALL}:
        raise SystemExit(f'update: with the combat byte clear it calls {sorted(hex(c) for c in calls)}')
    return len(reached)


def prove_capacity(capacity, ins):
    for i in ins:
        if i.mnemonic == 'call' or (i.mnemonic == 'jmp' and i.operands[0].type != capstone.CS_OP_IMM):
            raise SystemExit(f'capacity+{i.address - capacity:#x}: a call')
        if any(op.mem.base != x86.X86_REG_RSP for op in writes(i)):
            raise SystemExit(f'capacity+{i.address - capacity:#x}: a write outside the stack')


def main_discovery(binary):
    found = sss.main_discovery(binary)
    step = int(found['step']['rva'], 16)
    step_end = step + found['step']['size']
    slines, snames, _ = normalized(binary, step, step_end)
    update = callee_at(slines, snames, HANGAR_CALL, 'step')
    if hex(update) != found['hangar_update']:
        raise SystemExit('step: the hangar call is not the one tools/ship_step_skip.py names')
    update_end = extent(binary, update)
    ulines, unames, uins = normalized(binary, update, update_end)
    if shape(ulines) != UPDATE_SHAPE:
        raise SystemExit(f'update: not the reviewed shape ({shape(ulines)})')
    capacity = callee_at(ulines, unames, CAPACITY_CALL, 'update')
    capacity_end = extent(binary, capacity)
    clines, _, cins = normalized(binary, capacity, capacity_end)
    if shape(clines) != CAPACITY_SHAPE:
        raise SystemExit(f'capacity: not the reviewed shape ({shape(clines)})')
    tables = dict(step=slines, update=ulines)
    for owner, offset, expected in REVIEWED_LINES:
        got = tables[owner].get(offset)
        if got != expected:
            raise SystemExit(f'{owner}+{offset:#x}: reviewed `{expected}`, found `{got}`')
    reached = prove_update(binary, update, uins)
    prove_capacity(capacity, cins)
    return dict(micro=found['micro'], step=found['step'],
                update=describe(binary, update, update_end - update),
                capacity=describe(binary, capacity, capacity_end - capacity),
                shape=dict(update=shape(ulines), capacity=shape(clines)),
                hangar_call=hex(step + HANGAR_CALL), out_of_combat_instructions=reached)


KIND_CODES = dict(call=0, jump=1, rip=2, gs=3)
FIXTURE_ROUTINES = ('micro', 'step', 'update', 'capacity')
REVIEWED_KEYS = ('shape', 'hangar_call', 'update', 'capacity')
NOTE = ('Second mask word, bit 60, on ship_step_skip. The per-ship step (STEP) calls the hangar update (UPDATE) for '
        'every hangar of a ship; out of combat it only refills the hangar\'s stock and launch progress, from the hangar, '
        'its type, the ship\'s modifiers and the capacity (CAPACITY). The ship walk on the worker pool also runs the '
        'engine\'s update on a copy of each hangar of a ship out of combat, and the micro update\'s loop stores the two '
        'values and skips the step for a ship still out of combat; engine-checked passes let the step run and compare '
        'the stored fields. Off by default until its first bench. Proof: tests/hangar_refill_test.cpp, discovery: '
        'tools/hangar_refill.py.')


def write_manifest(binary, manifest_path):
    raw = manifest_path.read_bytes().decode('utf-8')
    manifest = json.loads(raw)
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    if 'ship_step_skip' not in manifest:
        raise SystemExit('hangar_refill rides on ship_step_skip, which this build does not offer')
    found = main_discovery(binary)
    for key in ('micro', 'step'):
        if manifest['ship_step_skip'][key] != found[key]:
            raise SystemExit(f'ship_step_skip.{key} in the manifest is not the code\'s')
    section = {k: v for k, v in found.items() if k not in ('micro', 'step')}
    manifest[SECTION] = section
    note = NOTE
    for key, value in (('(STEP)', f'({found["step"]["rva"]})'), ('(UPDATE)', f'({found["update"]["rva"]})'),
                       ('(CAPACITY)', f'({found["capacity"]["rva"]})')):
        note = note.replace(key, value)
    manifest['features'][SECTION] = dict(bit=2**60, word=2, state='standalone passed', note=note)
    text = json.dumps(manifest, indent=2) + '\n'
    if '\r\n' in raw:
        text = text.replace('\n', '\r\n')
    manifest_path.write_bytes(text.encode('utf-8'))
    print(f'{manifest_path}: hangar_refill written (update {found["update"]["rva"]}, capacity {found["capacity"]["rva"]})')


def fixture(binary, manifest_path, output):
    """hangar_refill.bin: b'SMTHRF01'; the routine count; per routine (micro, step, update, capacity): rva, size, bytes,
    the external count, then per external its kind (0 call, 1 jump, 2 rip, 3 gs), offset and target."""
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    stored = dict(manifest[SECTION], micro=manifest['ship_step_skip']['micro'], step=manifest['ship_step_skip']['step'])
    found = main_discovery(binary)
    for key in REVIEWED_KEYS + FIXTURE_ROUTINES:
        if stored[key] != found[key]:
            raise SystemExit(f'hangar_refill.{key}: the reviewed manifest says {stored[key]}, the code {found[key]}')
    data = bytearray(b'SMTHRF01' + struct.pack('<I', len(FIXTURE_ROUTINES)))
    for key in FIXTURE_ROUTINES:
        r = stored[key]
        rva, size = int(r['rva'], 16), r['size']
        data += struct.pack('<QI', rva, size) + binary.read(rva, size) + struct.pack('<I', len(r['externals']))
        for e in r['externals']:
            data += struct.pack('<IIQ', KIND_CODES[e['kind']], int(e['offset'], 16), int(e['target'], 16))
    output.mkdir(parents=True, exist_ok=True)
    (output / 'hangar_refill.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='hangar_refill.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'hangar_refill_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print('Wrote hangar_refill.bin; game was not launched')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', required=True)
    parser.add_argument('--expected-sha256')
    parser.add_argument('--fixture', type=Path)
    parser.add_argument('--manifest', type=Path)
    parser.add_argument('--write', action='store_true')
    parser.add_argument('--output', type=Path)
    args = parser.parse_args()
    expected = args.expected_sha256
    source = args.fixture or args.manifest
    if source:
        expected = json.loads(source.read_text(encoding='utf-8'))['executable']['sha256']
    if not expected:
        parser.error('supply --expected-sha256, --manifest or --fixture')
    try:
        binary = Binary(args.exe, expected_sha256=expected)
    except ValueError as error:
        raise SystemExit(str(error))
    if args.fixture:
        if not args.output:
            parser.error('--fixture needs --output')
        fixture(binary, args.fixture, args.output)
        return
    if args.manifest and args.write:
        write_manifest(binary, args.manifest)
        return
    result = main_discovery(binary)
    if not args.output:
        parser.error('--output is required for a discovery report')
    report = dict(executable_sha256=binary.sha256, game_launched=False, status='discovery report, not a manifest',
                  hangar_refill=result)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'update {result["update"]["rva"]}, capacity {result["capacity"]["rva"]}, hangar call {result["hangar_call"]}, '
          f'{result["out_of_combat_instructions"]} instructions out of combat; wrote {args.output}')


if __name__ == '__main__':
    main()
