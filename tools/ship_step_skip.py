"""Discovery report and test fixture for feature ship_step_skip. Static only; the game is never launched.

    python tools/ship_step_skip.py --exe <stellaris.exe> --expected-sha256 <hash> --output <report.json>
    python tools/ship_step_skip.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json
                                   --output research/private/<id>

Every micro update runs a serial loop over every live ship. For a ship whose fleet is alive and whose step flags allow
it, the loop calls the per-ship step. The step finds the ship's fleet, notes whether the fleet is in combat, and walks
the ship's component groups: in combat it fires each group's weapons, and always it calls the hangar update on each of
the group's hangars. For a ship out of combat whose groups hold no hangar, the step changes nothing. The feature finds
those ships on worker threads before the loop, and the loop's step call is skipped for them (src/ship_step_skip.hpp).

Rules, checked on the executable:

- The per-ship pass: the one routine that loads 'UpdateShipParallel, created %d random values, last one is %d'. The
  micro update: the routine holding the pass's one direct call; its instructions, with every global and callee
  replaced by its order of appearance, hash to MICRO_SHAPE. The step: the micro update's callee at STEP_CALL; its
  unwind entry and the entries chained to it hash to STEP_SHAPE. A shape fixes every register, offset and constant;
  only the globals and callees differ between builds. REVIEWED_LINES names the lines the feature's layout was read
  from, and each is compared.
- The runs the mid-routine hooks replace are whole instructions, 5 to 16 bytes, do not move rsp, and no branch of the
  micro update lands inside one:
    prepare  `mov r15d,esi ; mov rdi,rsi`: the per-ship loop's set-up, right after the per-ship pass returns
    serve    `shr ecx,8 ; test cl,1 ; jne NEXT ; mov rcx,rbx`: the last flag test before the step call
- The step reads the same fleet table and null fleet as the loop.
- The no-op, proven on the step's instructions: with the context's combat byte clear (the branch at STEP_COMBAT_TEST
  taken), every instruction the step can reach writes memory only on its own stack, and its only call is the hangar
  update, inside the loop over a group's hangars, which runs no time when the group holds none.

The fixture ship_step_skip.bin holds the micro update and the step.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

import capstone
from capstone import x86

from binary_query import Binary
from code_patches import text_section
from strike_craft_speed import check_run, describe, direct_callers, normalized, shape

ANCHOR = b'UpdateShipParallel, created %d random values, last one is %d\0'
MICRO_SHAPE = '1dd32547f273dafcca7276d95d4c370d4869ae66a6fb516d35f4653cb9e65116'
STEP_SHAPE = '05c3c35ba54ae81b2a1e8959f359706fe3fea221f7500fd8145dcc0063b316ff'

# Offsets inside the routines; a shape fixes them.
PASS_CALL = 0x977
STEP_CALL = 0xa11
HANGAR_CALL = 0x23f
HANGAR_LOOP = (0x227, 0x24c)     # count from the group, `jle` past the loop when it is zero, the call, the back edge
STEP_COMBAT_TEST = 0xd0          # `je` taken when the context's combat byte is clear
MICRO_RUNS = dict(prepare=(0x97c, 6), serve=(0xa06, 11))
MICRO_POINTS = dict(loop=0x982, step_call=0xa11, after_step=0xa16)
MICRO_GLOBALS = dict(ship_count_global='G52', ship_list_global='G54', fleet_table_global='G18', null_fleet_global='G19')
STEP_GLOBALS = dict(fleet_table_global='G0', null_fleet_global='G1')

# The lines the layout in src/ship_step_skip.hpp was read from: (routine, offset, normalized instruction).
REVIEWED_LINES = (
    ('micro', 0x83d, 'movsxd r12, dword ptr [r13 + 0x344]'), ('micro', 0x85f, 'mov dword ptr [G52], esi'),
    ('micro', 0x97c, 'mov r15d, esi'), ('micro', 0x97f, 'mov rdi, rsi'), ('micro', 0x982, 'test r12, r12'),
    ('micro', 0x985, 'jle +0xa67'), ('micro', 0x990, 'mov rax, qword ptr [G54]'),
    ('micro', 0x997, 'mov rbx, qword ptr [rax + rdi*8]'), ('micro', 0x99b, 'mov rdx, qword ptr [G18]'),
    ('micro', 0x9a7, 'mov r8d, dword ptr [rbx + 0xa58]'), ('micro', 0x9d4, 'mov rcx, qword ptr [G19]'),
    ('micro', 0x9e2, 'call qword ptr [rax + 0x20]'), ('micro', 0x9f0, 'call qword ptr [rax + 0x70]'),
    ('micro', 0x9f7, 'mov ecx, dword ptr [rbx + 0x510]'), ('micro', 0x9ff, 'shr eax, 5'),
    ('micro', 0xa04, 'jne +0xa16'), ('micro', 0xa06, 'shr ecx, 8'), ('micro', 0xa09, 'test cl, 1'),
    ('micro', 0xa0c, 'jne +0xa16'), ('micro', 0xa0e, 'mov rcx, rbx'), ('micro', 0xa16, 'mov eax, dword ptr [rbx + 0xb1c]'),
    ('micro', 0xa28, 'and dword ptr [rbx + 0x510], 0xfffffffb'), ('micro', 0xa58, 'inc r15d'),
    ('micro', 0xa5b, 'inc rdi'), ('micro', 0xa5e, 'cmp rdi, r12'), ('micro', 0xa61, 'jl +0x990'),
    ('step', 0x8, 'mov rdx, qword ptr [G0]'), ('step', 0x12, 'mov qword ptr [rsp + 0x20], rcx'),
    ('step', 0x1c, 'mov r8d, dword ptr [rcx + 0xa58]'), ('step', 0x2b, 'cmp eax, dword ptr [rdx + 0x20]'),
    ('step', 0x32, 'mov rax, qword ptr [rdx + 0x18]'), ('step', 0x39, 'mov rdx, qword ptr [rax + rcx*8 + 8]'),
    ('step', 0x43, 'cmp dword ptr [rdx + 0x30], r8d'), ('step', 0x49, 'mov rdx, qword ptr [G1]'),
    ('step', 0x55, 'mov rax, qword ptr [rdx + 0x810]'), ('step', 0x5c, 'cmp dword ptr [rax + 0x32c], 0'),
    ('step', 0x63, 'jne +0x69'), ('step', 0x65, 'xor al, al'), ('step', 0x69, 'cmp dword ptr [rdx + 0x7b4], 0'),
    ('step', 0x70, 'setne al'), ('step', 0x73, 'movsxd rsi, dword ptr [r13 + 0xa7c]'),
    ('step', 0x7a, 'mov byte ptr [rsp + 0x30], al'), ('step', 0xc0, 'cmp byte ptr [rsp + 0x30], 0'),
    ('step', 0xc5, 'mov rax, qword ptr [r13 + 0xa70]'), ('step', 0xcc, 'mov r14, qword ptr [rax + r12*8]'),
    ('step', 0xd0, 'je +0x227'), ('step', 0x227, 'movsxd rdi, dword ptr [r14 + 0x7c]'),
    ('step', 0x22d, 'test rdi, rdi'), ('step', 0x230, 'jle +0x24c'), ('step', 0x232, 'mov rcx, qword ptr [r14 + 0x70]'),
    ('step', 0x23b, 'mov rcx, qword ptr [rcx + rbx*8]'), ('step', 0x247, 'cmp rbx, rdi'), ('step', 0x24a, 'jl +0x232'),
)


def anchor_users(binary, text_rva, text):
    """Routines holding a RIP-relative `lea` of the anchor string."""
    at = binary.data.find(ANCHOR)
    if at < 0 or binary.data.find(ANCHOR, at + 1) >= 0:
        raise SystemExit('the UpdateShipParallel string is missing or not unique')
    target = binary.pe.get_rva_from_offset(at)
    users = set()
    for k in range(len(text) - 7):
        if text[k + 1] == 0x8d and text[k] in (0x48, 0x4c) and (text[k + 2] & 0xc7) == 0x05:
            if text_rva + k + 7 + struct.unpack_from('<i', text, k + 3)[0] == target:
                span = binary.enclosing(text_rva + k)
                if span:
                    users.add(span)
    return users


def extent(binary, begin):
    """The end of the routine starting at `begin`: its unwind entry and every entry chained to it right after."""
    entries = binary.pe.DIRECTORY_ENTRY_EXCEPTION
    i = binary.starts.index(begin)
    end = entries[i].struct.EndAddress
    while i + 1 < len(entries) and entries[i + 1].struct.BeginAddress == end:
        info = getattr(entries[i + 1], 'unwindinfo', None)
        if info is None or not info.Flags & 4:
            break
        i += 1
        end = entries[i].struct.EndAddress
    return end


def callee_at(lines, names, offset, label):
    text = lines.get(offset, '')
    if not text.startswith('call EXT'):
        raise SystemExit(f'{label}+{offset:#x}: `{text}` is not a direct call')
    return names[text[len('call EXT'):]]


def routine(binary, begin, end, expected, label):
    lines, names, ins = normalized(binary, begin, end)
    if shape(lines) != expected:
        raise SystemExit(f'{label}: its instructions do not have the reviewed shape ({shape(lines)}); '
                         'review tools/ship_step_skip.py')
    return lines, names, ins


def out_of_combat_path(step, ins):
    """Offsets the step can reach from its entry when the combat test's branch is taken."""
    by_offset = {i.address - step: i for i in ins}
    end = ins[-1].address + ins[-1].size - step
    reached, todo = set(), [0]
    while todo:
        offset = todo.pop()
        if offset in reached:
            continue
        if offset not in by_offset:
            raise SystemExit(f'step: a path reaches +{offset:#x}, which is not an instruction')
        reached.add(offset)
        i = by_offset[offset]
        after = offset + i.size
        if i.mnemonic == 'ret':
            continue
        if i.mnemonic.startswith('j'):
            op = i.operands[0]
            if op.type != capstone.CS_OP_IMM or not 0 <= op.imm - step < end:
                raise SystemExit(f'step+{offset:#x}: a jump the proof cannot follow')
            todo.append(op.imm - step)
            if offset == STEP_COMBAT_TEST:
                continue                     # the combat byte is clear: the branch is taken
            if i.mnemonic != 'jmp':
                todo.append(after)
            continue
        todo.append(after)
    return reached, by_offset


def prove_no_op(step, ins):
    """With the combat byte clear the step writes only its own stack, and calls only the hangar update in its loop."""
    reached, by_offset = out_of_combat_path(step, ins)
    for offset in sorted(reached):
        i = by_offset[offset]
        if i.mnemonic == 'call' and offset != HANGAR_CALL:
            raise SystemExit(f'step+{offset:#x}: a call on the out-of-combat path other than the hangar update')
        for op in i.operands:
            if op.type == capstone.CS_OP_MEM and op.access & capstone.CS_AC_WRITE and op.mem.base != x86.X86_REG_RSP:
                raise SystemExit(f'step+{offset:#x}: a write outside the stack on the out-of-combat path')
    if not HANGAR_LOOP[0] < HANGAR_CALL < HANGAR_LOOP[1] or HANGAR_CALL not in reached:
        raise SystemExit('step: the hangar update is not inside the hangar loop')
    return len(reached)


def main_discovery(binary):
    text_rva, text = text_section(binary)
    users = anchor_users(binary, text_rva, text)
    if len(users) != 1:
        raise SystemExit(f'per-ship pass: {len(users)} routines load the UpdateShipParallel string (expected 1)')
    (pass_begin, _), = users
    sites = direct_callers(binary, text_rva, text, pass_begin)
    if len(sites) != 1:
        raise SystemExit(f'per-ship pass: {len(sites)} direct callers (expected 1)')
    micro = binary.enclosing(sites[0])[0]
    micro_end = extent(binary, micro)
    if sites[0] - micro != PASS_CALL:
        raise SystemExit(f'micro update: the per-ship pass is called at +{sites[0] - micro:#x}, reviewed +{PASS_CALL:#x}')
    mlines, mnames, mins = routine(binary, micro, micro_end, MICRO_SHAPE, 'micro update')
    step = callee_at(mlines, mnames, STEP_CALL, 'micro')
    step_end = extent(binary, step)
    slines, snames, sins = routine(binary, step, step_end, STEP_SHAPE, 'per-ship step')
    tables = dict(micro=mlines, step=slines)
    for owner, offset, expected in REVIEWED_LINES:
        got = tables[owner].get(offset)
        if got != expected:
            raise SystemExit(f'{owner}+{offset:#x}: reviewed `{expected}`, found `{got}`')
    for key, name in STEP_GLOBALS.items():
        if snames[name] != mnames[MICRO_GLOBALS[key]]:
            raise SystemExit(f'step: its {key} is not the loop\'s')
    reached = prove_no_op(step, sins)
    result = dict(micro=describe(binary, micro, micro_end - micro), step=describe(binary, step, step_end - step),
                  shape=dict(micro=MICRO_SHAPE, step=STEP_SHAPE), pass_call=hex(sites[0]),
                  hangar_update=hex(callee_at(slines, snames, HANGAR_CALL, 'step')), no_op_path_instructions=reached)
    for key, name in MICRO_GLOBALS.items():
        result[key] = hex(mnames[name])
    for key, (offset, length) in MICRO_RUNS.items():
        check_run(f'micro.{key}', micro, mlines, mins, offset, length)
        result[key] = dict(site=hex(micro + offset), length=length, original=binary.read(micro + offset, length).hex())
    for key, offset in MICRO_POINTS.items():
        if offset not in mlines:
            raise SystemExit(f'micro.{key}: +{offset:#x} is not an instruction')
        result[key] = hex(micro + offset)
    return result


KIND_CODES = dict(call=0, jump=1, rip=2, gs=3)
FIXTURE_ROUTINES = ('micro', 'step')
REVIEWED_KEYS = ('shape', 'pass_call', 'hangar_update', *MICRO_GLOBALS, *MICRO_RUNS, *MICRO_POINTS)


def fixture(binary, manifest_path, output):
    """ship_step_skip.bin: b'SMTSSS01'; the routine count; per routine (micro, step): rva, size, bytes, the external
    count, then per external its kind (0 call, 1 jump, 2 rip, 3 gs), offset and target."""
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    reviewed = manifest['ship_step_skip']
    found = main_discovery(binary)
    for key in REVIEWED_KEYS + FIXTURE_ROUTINES:
        if reviewed[key] != found[key]:
            raise SystemExit(f'ship_step_skip.{key}: the reviewed manifest says {reviewed[key]}, the code {found[key]}')
    data = bytearray(b'SMTSSS01' + struct.pack('<I', len(FIXTURE_ROUTINES)))
    for name in FIXTURE_ROUTINES:
        r = reviewed[name]
        rva, size = int(r['rva'], 16), r['size']
        data += struct.pack('<QI', rva, size) + binary.read(rva, size) + struct.pack('<I', len(r['externals']))
        for e in r['externals']:
            data += struct.pack('<IIQ', KIND_CODES[e['kind']], int(e['offset'], 16), int(e['target'], 16))
    output.mkdir(parents=True, exist_ok=True)
    (output / 'ship_step_skip.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='ship_step_skip.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'ship_step_skip_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print('Wrote ship_step_skip.bin; game was not launched')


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
    result = main_discovery(binary)
    report = dict(executable_sha256=binary.sha256, game_launched=False, status='discovery report, not a manifest',
                  ship_step_skip=result)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'micro {result["micro"]["rva"]}, step {result["step"]["rva"]}, prepare {result["prepare"]["site"]}, '
          f'serve {result["serve"]["site"]}, no-op path {result["no_op_path_instructions"]} instructions; '
          f'wrote {args.output}')


if __name__ == '__main__':
    main()
