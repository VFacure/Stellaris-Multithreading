"""Discovery report, manifest section and test fixture for feature fleet_prefetch. Static only; the game is never
launched.

    python tools/fleet_prefetch.py --exe <stellaris.exe> --expected-sha256 <hash> --output <report.json>
    python tools/fleet_prefetch.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json --write
    python tools/fleet_prefetch.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json
                                   --output research/private/<id>

Ten times a game day the micro update runs two serial loops over every fleet, on the main thread, that mostly wait on
memory: the movement routine's apply loop, which calls the movement apply for every fleet's movement record, and the
micro update's third loop, which looks every fleet up and calls the per-fleet micro step. The feature redirects each
loop's one call to its per-fleet routine through a relay that keeps every argument register and the stack, asks for the
lines the routine will read a few fleets later, and jumps to the routine (src/fleet_prefetch.hpp).

Rules, checked on the executable:

- The micro update is found as tools/ship_step_skip.py finds it and has its reviewed shape. Its callee at STEP_CALL is
  the per-fleet micro step and its callee at MOVE_CALL the movement routine; the movement routine's callee at APPLY_CALL
  is the movement apply, and the apply's first callee is the fleet check. Each has its reviewed shape: every register,
  offset and constant is fixed; only the globals and callees differ between builds.
- REVIEWED_LINES names the instructions the relays rely on, and each is compared: the loops' index, count and frame
  registers, the array and list the relays read, the fleet table lookup, and the fields whose lines are asked for.
- The registers the relays read hold the loop's values at the call: in each loop body no instruction writes the index,
  the count or the frame register except the loop's own increment of the index, and the body's calls are to engine
  routines, which keep them (the x64 calling convention).
- Each redirected site is a direct `call rel32` to its routine, decoded as an instruction of its loop.

The fixture fleet_prefetch.bin holds the micro update, the micro step, the movement routine and the movement apply.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

from capstone import x86

from binary_query import Binary
from code_patches import text_section
from ship_step_skip import MICRO_SHAPE, anchor_users, extent
from strike_craft_speed import describe, direct_callers, normalized, shape

STEP_SHAPE = '408ae8c8b2dc287ce6bf063844b631165b2a5215050f20d55a05a8c0209a5b17'
MOVE_SHAPE = '0125abf566b84549c0ae0502d6a043fbe4aaa1e1a4afef8eddc1c1fd0eb1641a'
APPLY_SHAPE = '09af6b559f4d50b810fe603d876e146c58b378f7267e7babcfbf4db7949b0eca'
CHECK_SHAPE = '8bcdc2c471c7673d9e1e36207bcb179d1fc45ef7d6d33c93f218189ed2017f41'
STEP_CALL = 0x5e8      # in the micro update: the third loop's call of the micro step
MOVE_CALL = 0x96d      # in the micro update: the call of the movement routine
APPLY_CALL = 0x1f8     # in the movement routine: the apply loop's call of the apply
CHECK_CALL = 0x19      # in the apply: the fleet check
STEP_LOOP = (0x4a2, 0x753)    # the third loop's body, from its head to the instruction after its back edge
APPLY_LOOP = (0x1f0, 0x205)   # the apply loop's body, likewise
MICRO_GLOBALS = dict(fleet_list_global='G8', fleet_table_global='G18')

# The lines the layout in src/fleet_prefetch.hpp was read from: (routine, offset, normalized instruction).
REVIEWED_LINES = (
    # The third loop: index rdi from 0, count r15, the fleet id list, the fleet table lookup, the fields it reads.
    ('micro', 0x483, 'mov rdi, rsi'), ('micro', 0x48d, 'mov r15, qword ptr [rsp + 0x40]'),
    ('micro', 0x4a2, 'mov rdx, qword ptr [G18]'), ('micro', 0x4a9, 'test rdx, rdx'),
    ('micro', 0x4ae, 'mov rax, qword ptr [G8]'), ('micro', 0x4b5, 'mov r8d, dword ptr [rax + rdi*4]'),
    ('micro', 0x4bc, 'and eax, 0xffffff'), ('micro', 0x4c1, 'cmp eax, dword ptr [rdx + 0x20]'),
    ('micro', 0x4c8, 'add rcx, rcx'), ('micro', 0x4cb, 'mov rax, qword ptr [rdx + 0x18]'),
    ('micro', 0x4cf, 'mov rbx, qword ptr [rax + rcx*8 + 8]'), ('micro', 0x4d9, 'cmp dword ptr [rbx + 0x30], r8d'),
    ('micro', 0x4e6, 'lea rcx, [rbx + 0x18]'), ('micro', 0x4f8, 'mov rdx, qword ptr [rbx + 0x810]'),
    ('micro', 0x504, 'mov eax, dword ptr [rdx + 0x1268]'), ('micro', 0x511, 'cmp dword ptr [rdx + 0x32c], 0'),
    ('micro', 0x51a, 'cmp dword ptr [rbx + 0x7b4], 0'), ('micro', 0x5e5, 'mov rcx, rbx'),
    ('micro', 0x747, 'inc rdi'), ('micro', 0x74a, 'cmp rdi, r15'), ('micro', 0x74d, 'jl +0x4a2'),
    # The micro step's first reads: the flags, the orders.
    ('step', 0x10, 'mov ecx, dword ptr [rcx + 0x1268]'), ('step', 0x60, 'cmp dword ptr [rbx + 0x1224], 0'),
    ('step', 0x6d, 'mov rax, qword ptr [rbx + 0x1218]'),
    # The apply loop: index rbx from 0, count r15, the records' array at [rbp + 8].
    ('move', 0x78, 'mov qword ptr [rbp + 8], rcx'), ('move', 0x1e8, 'mov rbx, r13'), ('move', 0x1eb, 'test r15d, r15d'),
    ('move', 0x1f0, 'mov rcx, qword ptr [rbp + 8]'), ('move', 0x1f4, 'mov rcx, qword ptr [rcx + rbx*8]'),
    ('move', 0x1fd, 'inc rbx'), ('move', 0x200, 'cmp rbx, r15'), ('move', 0x203, 'jl +0x1f0'),
    # The apply's reads: the record's fleet, the fleet's flags, the record's state and arrival entry.
    ('apply', 0x15, 'mov rcx, qword ptr [rcx + 8]'), ('apply', 0x2a, 'mov ecx, dword ptr [rax + 0x1268]'),
    ('apply', 0x49, 'cmp dword ptr [rbx + 0x180], 4'), ('apply', 0x105, 'cmp dword ptr [rbx + 0x188], -1'),
    ('apply', 0x1d0, 'lea rcx, [rbx + 0x188]'),
    # The fleet check: the flags, the ship counts, the kind byte and the owner.
    ('check', 0x4, 'mov eax, dword ptr [rcx + 0x1268]'), ('check', 0x11, 'mov eax, dword ptr [rcx + 0x32c]'),
    ('check', 0x1b, 'cmp dword ptr [rcx + 0x1340], eax'), ('check', 0x23, 'movzx edx, byte ptr [rcx + 0x1280]'),
    ('check', 0x42, 'mov edx, dword ptr [rcx + 0x44c]'),
)
# What each loop's relay reads: the index, the count and (apply loop) the frame register.
LOOP_REGISTERS = dict(micro=(STEP_LOOP, {x86.X86_REG_RDI, x86.X86_REG_EDI, x86.X86_REG_DI, x86.X86_REG_DIL},
                             {x86.X86_REG_R15, x86.X86_REG_R15D, x86.X86_REG_R15W, x86.X86_REG_R15B}, set(), 0x747),
                      move=(APPLY_LOOP, {x86.X86_REG_RBX, x86.X86_REG_EBX, x86.X86_REG_BX, x86.X86_REG_BL},
                            {x86.X86_REG_R15, x86.X86_REG_R15D, x86.X86_REG_R15W, x86.X86_REG_R15B},
                            {x86.X86_REG_RBP, x86.X86_REG_EBP, x86.X86_REG_BP, x86.X86_REG_BPL}, 0x1fd))


def callee_at(lines, names, offset, label):
    text = lines.get(offset, '')
    if not text.startswith('call EXT'):
        raise SystemExit(f'{label}+{offset:#x}: `{text}` is not a direct call')
    return names[text[len('call EXT'):]]


def reviewed(binary, begin, end, expected, label):
    lines, names, ins = normalized(binary, begin, end)
    if expected is not None and shape(lines) != expected:
        raise SystemExit(f'{label}: its instructions do not have the reviewed shape ({shape(lines)}); '
                         'review tools/fleet_prefetch.py')
    return lines, names, ins


def prove_registers(label, begin, ins, loop, index, count, frame, increment):
    """No instruction of the loop body writes the index, count or frame register, except the index's increment."""
    checked = 0
    for i in ins:
        offset = i.address - begin
        if not loop[0] <= offset < loop[1]:
            continue
        checked += 1
        _, written = i.regs_access()
        for reg in written:
            if reg in index and offset == increment:
                continue
            if reg in index | count | frame:
                raise SystemExit(f'{label}+{offset:#x}: `{i.mnemonic} {i.op_str}` writes a register the relay reads')
        if i.mnemonic in ('push', 'pop') or (i.mnemonic != 'call' and x86.X86_REG_RSP in written):
            raise SystemExit(f'{label}+{offset:#x}: the loop body moves rsp')
        if i.mnemonic.startswith('j') and i.operands[0].type == x86.X86_OP_IMM:
            goal = i.operands[0].imm - begin
            if not loop[0] <= goal <= loop[1]:
                raise SystemExit(f'{label}+{offset:#x}: a branch leaves the loop body (+{goal:#x})')
        elif i.mnemonic.startswith('j'):
            raise SystemExit(f'{label}+{offset:#x}: an indirect jump in the loop body')
    return checked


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
    mlines, mnames, mins = reviewed(binary, micro, micro_end, MICRO_SHAPE, 'micro update')
    step = callee_at(mlines, mnames, STEP_CALL, 'micro')
    move = callee_at(mlines, mnames, MOVE_CALL, 'micro')
    step_end, move_end = extent(binary, step), extent(binary, move)
    slines, _, _ = reviewed(binary, step, step_end, STEP_SHAPE, 'micro step')
    vlines, vnames, vins = reviewed(binary, move, move_end, MOVE_SHAPE, 'movement routine')
    apply_ = callee_at(vlines, vnames, APPLY_CALL, 'move')
    apply_end = extent(binary, apply_)
    alines, anames, _ = reviewed(binary, apply_, apply_end, APPLY_SHAPE, 'movement apply')
    check = callee_at(alines, anames, CHECK_CALL, 'apply')
    check_end = binary.enclosing(check)[1] if binary.enclosing(check) and binary.enclosing(check)[0] == check else None
    if check_end is None:
        raise SystemExit('fleet check: not a routine start')
    clines, _, _ = reviewed(binary, check, check_end, CHECK_SHAPE, 'fleet check')
    tables = dict(micro=mlines, step=slines, move=vlines, apply=alines, check=clines)
    for owner, offset, expected in REVIEWED_LINES:
        got = tables[owner].get(offset)
        if got != expected:
            raise SystemExit(f'{owner}+{offset:#x}: reviewed `{expected}`, found `{got}`')
    body = {}
    for label, (begin, ins) in dict(micro=(micro, mins), move=(move, vins)).items():
        loop, index, count, frame, increment = LOOP_REGISTERS[label]
        body[label] = prove_registers(label, begin, ins, loop, index, count, frame, increment)
    result = dict(micro=describe(binary, micro, micro_end - micro), step=describe(binary, step, step_end - step),
                  movement=describe(binary, move, move_end - move), apply=describe(binary, apply_, apply_end - apply_),
                  check=describe(binary, check, check_end - check),
                  shape=dict(micro=MICRO_SHAPE, step=STEP_SHAPE, movement=MOVE_SHAPE, apply=APPLY_SHAPE,
                             check=CHECK_SHAPE),
                  step_call=hex(micro + STEP_CALL), apply_call=hex(move + APPLY_CALL),
                  loop_instructions=dict(step=body['micro'], apply=body['move']))
    for key, name in MICRO_GLOBALS.items():
        result[key] = hex(mnames[name])
    return result


KIND_CODES = dict(call=0, jump=1, rip=2, gs=3)
FIXTURE_ROUTINES = ('micro', 'step', 'movement', 'apply')
REVIEWED_KEYS = ('shape', 'step_call', 'apply_call', 'check', *MICRO_GLOBALS)
NOTE = ('Second mask word, bit 57. The micro update (MICRO) runs two serial loops over every fleet on the main thread: '
        'its third loop calls the per-fleet micro step (STEP) at STEP_CALL, and the movement routine (MOVE) calls the '
        'movement apply (APPLY) for every fleet\'s movement record at APPLY_CALL. Both calls go through a relay that keeps '
        'every argument register and the stack, asks for the lines the routine reads a few fleets ahead (the record\'s '
        'fleet, flags, ship counts, kind and owner; the fleet\'s id, combat part, orders and flags) and jumps to the '
        'routine. Prefetches change no memory, so the loops run as the engine\'s. Off by default until its first bench. '
        'Proof: tests/fleet_prefetch_test.cpp, discovery: tools/fleet_prefetch.py.')


def write_manifest(binary, manifest_path):
    raw = manifest_path.read_bytes().decode('utf-8')
    manifest = json.loads(raw)
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    found = main_discovery(binary)
    manifest['fleet_prefetch'] = found
    note = NOTE
    for key, value in (('STEP_CALL', found['step_call']), ('APPLY_CALL', found['apply_call']),
                       ('(MICRO)', f'({found["micro"]["rva"]})'), ('(STEP)', f'({found["step"]["rva"]})'),
                       ('(MOVE)', f'({found["movement"]["rva"]})'), ('(APPLY)', f'({found["apply"]["rva"]})')):
        note = note.replace(key, value)
    manifest['features']['fleet_prefetch'] = dict(bit=2**57, word=2, state='standalone passed', note=note)
    text = json.dumps(manifest, indent=2) + '\n'
    if '\r\n' in raw:
        text = text.replace('\n', '\r\n')    # a CRLF manifest stays CRLF, so no other line changes
    manifest_path.write_bytes(text.encode('utf-8'))
    print(f'{manifest_path}: fleet_prefetch written (micro {found["micro"]["rva"]}, apply call {found["apply_call"]}, '
          f'step call {found["step_call"]})')


def fixture(binary, manifest_path, output):
    """fleet_prefetch.bin: b'SMTFPF01'; the routine count; per routine (micro, step, movement, apply): rva, size, bytes, the
    external count, then per external its kind (0 call, 1 jump, 2 rip, 3 gs), offset and target."""
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    stored = manifest['fleet_prefetch']
    found = main_discovery(binary)
    for key in REVIEWED_KEYS + FIXTURE_ROUTINES:
        if stored[key] != found[key]:
            raise SystemExit(f'fleet_prefetch.{key}: the reviewed manifest says {stored[key]}, the code {found[key]}')
    data = bytearray(b'SMTFPF01' + struct.pack('<I', len(FIXTURE_ROUTINES)))
    for name in FIXTURE_ROUTINES:
        r = stored[name]
        rva, size = int(r['rva'], 16), r['size']
        data += struct.pack('<QI', rva, size) + binary.read(rva, size) + struct.pack('<I', len(r['externals']))
        for e in r['externals']:
            data += struct.pack('<IIQ', KIND_CODES[e['kind']], int(e['offset'], 16), int(e['target'], 16))
    output.mkdir(parents=True, exist_ok=True)
    (output / 'fleet_prefetch.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='fleet_prefetch.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'fleet_prefetch_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print('Wrote fleet_prefetch.bin; game was not launched')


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
                  fleet_prefetch=result)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'micro {result["micro"]["rva"]}, step call {result["step_call"]}, apply call {result["apply_call"]}, '
          f'loop bodies {result["loop_instructions"]} instructions; wrote {args.output}')


if __name__ == '__main__':
    main()
