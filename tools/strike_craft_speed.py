"""Discovery report and test fixture for feature strike_craft_speed. Static only; the game is never launched.

    python tools/strike_craft_speed.py --exe <stellaris.exe> --expected-sha256 <hash> --output <report.json>
    python tools/strike_craft_speed.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json
                                       --output research/private/<id>

Every micro update the strike craft manager runs its own parallel pass and then a serial loop, last craft first. For
each craft that is alive the loop calls the per-craft update. That update opens by computing the craft's top speed:
it finds the craft's ship, takes the ship's modifier container from a getter, sums the type's speed modifiers found in
the container, looks one fixed modifier up, and scales the type's base speed. Only then does it look at the target.
The feature computes that speed for every craft on worker threads before the loop, and the update takes it from a
table (src/strike_craft_speed.hpp).

Rules, checked on the executable:

- The update: the one routine that loads the path of strike_craft.cpp and whose instructions, with every global and
  callee replaced by its order of appearance, hash to UPDATE_SHAPE. The manager: the routine holding the update's one
  direct call; its instructions hash to MANAGER_SHAPE the same way. A shape fixes every register, offset and constant
  of the routine; only the globals and callees differ between builds. REVIEWED_LINES names the lines the feature's
  layout was read from, and each is compared.
- The runs the mid-routine hooks replace are whole instructions, 5 to 16 bytes, do not move rsp, and no branch of
  their routine lands inside one:
    prepare  manager  `mov esi,[rbp+0x1c] ; sub esi,1 ; mov [rsp+0x70],esi ; js EXIT`: the serial loop's set-up
    end      manager  `mov rbx,[rsp+0x80]` at EXIT: the first instruction of the epilogue
    serve    update   `mov r12,[rsi+0x130] ; xor ecx,ecx ; mov r14,[defs]`: right after the container getter returns
    check    update   `mov rcx,[rsi+0x80] ; mov rax,rbx`: where the computed speed is first used
    hit      update   `cmp byte [flag],0 ; jne SET`: the first instruction only a craft in range of its target reaches
- The update has one direct caller, the manager's loop.

The fixture strike_craft_speed.bin holds the update and the manager.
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
from extract_test_kernels import externals

SOURCE_PATH = b'source\\strike_craft.cpp\0'
UPDATE_SHAPE = 'e55ff62032dc8f4a7c7fd2d2b6e946cc45ecc8119aaa982efaec9c3fa3ea1213'
MANAGER_SHAPE = '18dbfa66c0c16616a85ac441225d8e0739b926c8c6bf8175bb6b04fa292bd854'

# Offsets inside the routines; a shape fixes them.
UPDATE_RUNS = dict(serve=(0xb0, 16), check=(0x35c, 10), hit=(0x49e, 13))
UPDATE_POINTS = dict(serve_resume=0xc0, served=0x366, hit_clear=0x4ab, hit_set=0x53c)
MANAGER_RUNS = dict(prepare=(0x4c, 16), end=(0x28d, 8))
MANAGER_POINTS = dict(loop=0x5c, exit=0x28d, end_resume=0x295)
UPDATE_GLOBALS = dict(ship_table_global='G0', null_ship_global='G1', modifier_defs_global='G4', hit_flag_global='G8')
MANAGER_GLOBALS = dict(craft_table_global='G2', null_craft_global='G3')
UPDATE_CALL_IN_MANAGER = 0x150

# The lines the layout in src/strike_craft_speed.hpp was read from: (routine, offset, normalized instruction).
REVIEWED_LINES = (
    ('manager', 0x4c, 'mov esi, dword ptr [rbp + 0x1c]'), ('manager', 0x4f, 'sub esi, 1'),
    ('manager', 0x52, 'mov dword ptr [rsp + 0x70], esi'), ('manager', 0x56, 'js +0x28d'),
    ('manager', 0x75, 'mov rax, qword ptr [rbp + 0x10]'), ('manager', 0x79, 'mov edx, dword ptr [r12 + rax]'),
    ('manager', 0x7f, 'and eax, 0xffffff'), ('manager', 0x84, 'cmp eax, dword ptr [rdi + 0x20]'),
    ('manager', 0x8e, 'mov rax, qword ptr [rdi + 0x18]'), ('manager', 0x92, 'mov rbx, qword ptr [rax + rcx*8 + 8]'),
    ('manager', 0x9c, 'cmp dword ptr [rbx + 8], edx'), ('manager', 0xa1, 'mov rbx, qword ptr [G3]'),
    ('manager', 0xa8, 'movzx eax, byte ptr [rbx + 0x154]'), ('manager', 0xb7, 'cmp byte ptr [rbx + 0x155], al'),
    ('manager', 0x150, 'call EXTE9'), ('manager', 0x278, 'mov dword ptr [rbp + 0x1c], eax'),
    ('manager', 0x28d, 'mov rbx, qword ptr [rsp + 0x80]'), ('manager', 0x295, 'add rsp, 0x30'),
    ('update', 0x17, 'mov rdx, qword ptr [G0]'), ('update', 0x26, 'mov r8d, dword ptr [rcx + 0xc0]'),
    ('update', 0x35, 'cmp eax, dword ptr [rdx + 0x20]'), ('update', 0x3c, 'mov rax, qword ptr [rdx + 0x18]'),
    ('update', 0x43, 'mov r15, qword ptr [rax + rcx*8 + 8]'), ('update', 0x4d, 'cmp dword ptr [r15 + 0x18], r8d'),
    ('update', 0x53, 'mov r15, qword ptr [G1]'), ('update', 0xa2, 'mov rax, qword ptr [r15 + 0x40]'),
    ('update', 0xa6, 'lea rcx, [r15 + 0x40]'), ('update', 0xaa, 'call qword ptr [rax + 0x90]'),
    ('update', 0xb0, 'mov r12, qword ptr [rsi + 0x130]'), ('update', 0xb7, 'xor ecx, ecx'),
    ('update', 0xb9, 'mov r14, qword ptr [G4]'), ('update', 0xc0, 'mov r11, rax'),
    ('update', 0xc9, 'movsxd rbx, dword ptr [r12 + 0x844]'), ('update', 0xda, 'mov r10, qword ptr [r12 + 0x838]'),
    ('update', 0xe8, 'movsxd rdi, dword ptr [rax + 0x1c]'), ('update', 0xec, 'add r10, 0x3c'),
    ('update', 0xf0, 'movsxd r8, dword ptr [r10]'), ('update', 0xf9, 'mov rax, qword ptr [r11 + 0x10]'),
    ('update', 0x100, 'cmp dword ptr [rax], r8d'), ('update', 0x113, 'mov rax, qword ptr [r11 + 0x38]'),
    ('update', 0x117, 'add rdx, rdx'), ('update', 0x11a, 'imul r8, r8, 0xb0'),
    ('update', 0x121, 'mov rax, qword ptr [rax + rdx*8]'), ('update', 0x125, 'mov edx, dword ptr [r8 + r14 + 0xa8]'),
    ('update', 0x12d, 'shr edx, 5'), ('update', 0x13e, 'cmp rax, r12'), ('update', 0x14d, 'add r10, 0x48'),
    ('update', 0x164, 'lea rax, [rcx + 0x186a0]'), ('update', 0x16b, 'mov ecx, 0x1388'),
    ('update', 0x177, 'movsxd rax, dword ptr [r11 + 0x1c]'), ('update', 0x190, 'cmp dword ptr [rax], 0x1be'),
    ('update', 0x1a9, 'mov rdx, qword ptr [r12 + 0x1190]'), ('update', 0x1b1, 'lea r10, [rax + 0x186a0]'),
    ('update', 0x1b8, 'mov r8d, 0xb504f333'), ('update', 0x1be, 'movabs r9, 0x16a09e666'),
    ('update', 0x1de, 'movabs r12, 0x29f16b11c6d1e109'), ('update', 0x212, 'mov edx, dword ptr [r14 + 0x13348]'),
    ('update', 0x28a, 'mov r14d, 0xffffffff'), ('update', 0x29d, 'movabs rax, 0x53e2d6238da3'),
    ('update', 0x2a7, 'movabs rdx, 0xa7c5ac471b46'), ('update', 0x2d8, 'movabs rdx, 0x2540be400'),
    ('update', 0x35c, 'mov rcx, qword ptr [rsi + 0x80]'), ('update', 0x363, 'mov rax, rbx'),
    ('update', 0x366, 'add rcx, 0x2710'), ('update', 0x49e, 'cmp byte ptr [G8], 0'), ('update', 0x4a5, 'jne +0x53c'),
)


def rip_target(ins):
    for op in ins.operands:
        if op.type == capstone.CS_OP_MEM and op.mem.base == x86.X86_REG_RIP:
            return ins.address + ins.size + op.mem.disp
    return None


def normalized(binary, begin, end):
    """The routine's instructions with each global and callee named by its order of first appearance (G0, E1, ...) and
    each inner branch by its target's offset: (lines as {offset: text}, names as {name: address}, instructions)."""
    ins = list(binary.cs.disasm(binary.read(begin, end - begin), begin))
    if sum(i.size for i in ins) != end - begin:
        raise SystemExit(f'{begin:#x}: incomplete decode')
    names, lines = {}, {}
    for i in ins:
        text = f'{i.mnemonic} {i.op_str}'.strip()
        target = rip_target(i)
        if target is not None:
            name = names.setdefault(target, f'G{len(names)}')
            a = text.index('[rip')
            text = text[:a] + f'[{name}]' + text[text.index(']', a) + 1:]
        elif (i.mnemonic.startswith('j') or i.mnemonic == 'call') and i.operands[0].type == capstone.CS_OP_IMM:
            goal = i.operands[0].imm
            if begin <= goal < end:
                text = f'{i.mnemonic} +{goal - begin:#x}'
            else:
                text = f'{i.mnemonic} EXT' + names.setdefault(goal, f'E{len(names)}')
        lines[i.address - begin] = text
    return lines, {name: address for address, name in names.items()}, ins


def shape(lines):
    return hashlib.sha256('\n'.join(lines[k] for k in sorted(lines)).encode()).hexdigest()


def describe(binary, rva, size):
    code = binary.read(rva, size)
    return dict(rva=hex(rva), size=size, sha256=hashlib.sha256(code).hexdigest(),
                externals=[dict(kind=k, offset=hex(o), target=hex(t)) for k, o, t in externals(binary, code, rva)])


def source_users(binary, text_rva, text):
    """Routines holding `lea rcx, [rip + the strike_craft.cpp path]`."""
    at = binary.data.find(SOURCE_PATH)
    if at < 0 or binary.data.find(SOURCE_PATH, at + 1) >= 0:
        raise SystemExit('the strike_craft.cpp path is missing or not unique')
    start = binary.data.rfind(b'C:\\', 0, at)
    path_rva = binary.pe.get_rva_from_offset(start)
    users = set()
    for begin, end in binary.functions:
        if not text_rva <= begin < text_rva + len(text):
            continue
        chunk = binary.read(begin, end - begin)
        k = chunk.find(b'\x48\x8d\x0d')
        while k >= 0:
            if begin + k + 7 + struct.unpack_from('<i', chunk, k + 3)[0] == path_rva:
                users.add((begin, end))
            k = chunk.find(b'\x48\x8d\x0d', k + 1)
    return users


def direct_callers(binary, text_rva, text, target):
    """Addresses of the decoded `call rel32` instructions to `target`."""
    sites = []
    k = text.find(b'\xe8')
    while k >= 0:
        if k + 5 <= len(text) and text_rva + k + 5 + struct.unpack_from('<i', text, k + 1)[0] == target:
            at = text_rva + k
            span = binary.enclosing(at)
            if span and any(i.address == at for i in binary.cs.disasm(binary.read(span[0], span[1] - span[0]), span[0])):
                sites.append(at)
        k = text.find(b'\xe8', k + 1)
    return sites


def check_run(name, begin, lines, ins, offset, length):
    """The run is whole instructions that do not move rsp, and no branch of the routine lands inside it."""
    inside = [i for i in ins if offset <= i.address - begin < offset + length]
    if not inside or inside[0].address - begin != offset or sum(i.size for i in inside) != length or not 5 <= length <= 16:
        raise SystemExit(f'{name}: the run is not whole instructions of 5 to 16 bytes')
    for i in inside:
        if i.mnemonic in ('push', 'pop', 'call', 'ret', 'enter', 'leave') or \
                (i.operands and i.operands[0].type == capstone.CS_OP_REG and i.operands[0].reg == x86.X86_REG_RSP):
            raise SystemExit(f'{name}: the run moves rsp at {i.address:#x}')
    for text in lines.values():
        if '+0x' in text and text.split(' ')[0].startswith(('j', 'call')) and text.split('+')[-1].startswith('0x'):
            try:
                goal = int(text.rsplit('+', 1)[1], 16)
            except ValueError:
                continue
            if text.split(' ')[1].startswith('+') and offset < goal < offset + length:
                raise SystemExit(f'{name}: a branch lands inside the run at +{goal:#x}')


def main_discovery(binary):
    text_rva, text = text_section(binary)
    found = []
    for begin, end in source_users(binary, text_rva, text):
        lines, names, ins = normalized(binary, begin, end)
        if shape(lines) == UPDATE_SHAPE:
            found.append((begin, end, lines, names, ins))
    if len(found) != 1:
        raise SystemExit(f'update: {len(found)} routines that load the strike_craft.cpp path have the reviewed shape (expected 1)')
    update, update_end, ulines, unames, uins = found[0]
    sites = direct_callers(binary, text_rva, text, update)
    if len(sites) != 1:
        raise SystemExit(f'update: {len(sites)} direct callers (expected 1)')
    manager, manager_end = binary.enclosing(sites[0])
    mlines, mnames, mins = normalized(binary, manager, manager_end)
    if shape(mlines) != MANAGER_SHAPE:
        raise SystemExit('manager: its instructions do not have the reviewed shape; review tools/strike_craft_speed.py')
    if sites[0] - manager != UPDATE_CALL_IN_MANAGER:
        raise SystemExit('manager: the update is not called where the reviewed loop calls it')
    for routine, offset, expected in REVIEWED_LINES:
        got = (mlines if routine == 'manager' else ulines).get(offset)
        if got != expected:
            raise SystemExit(f'{routine}+{offset:#x}: reviewed `{expected}`, found `{got}`')
    result = dict(update=describe(binary, update, update_end - update), manager=describe(binary, manager, manager_end - manager),
                  shape=dict(update=UPDATE_SHAPE, manager=MANAGER_SHAPE), update_call=hex(sites[0]))
    for key, name in UPDATE_GLOBALS.items():
        result[key] = hex(unames[name])
    for key, name in MANAGER_GLOBALS.items():
        result[key] = hex(mnames[name])
    for key, (offset, length) in UPDATE_RUNS.items():
        check_run(f'update.{key}', update, ulines, uins, offset, length)
        result[key] = dict(site=hex(update + offset), length=length, original=binary.read(update + offset, length).hex())
    for key, (offset, length) in MANAGER_RUNS.items():
        check_run(f'manager.{key}', manager, mlines, mins, offset, length)
        result[key] = dict(site=hex(manager + offset), length=length, original=binary.read(manager + offset, length).hex())
    for key, offset in UPDATE_POINTS.items():
        if offset not in ulines:
            raise SystemExit(f'update.{key}: +{offset:#x} is not an instruction')
        result[key] = hex(update + offset)
    for key, offset in MANAGER_POINTS.items():
        if offset not in mlines:
            raise SystemExit(f'manager.{key}: +{offset:#x} is not an instruction')
        result[key] = hex(manager + offset)
    return result


KIND_CODES = dict(call=0, jump=1, rip=2, gs=3)
FIXTURE_ROUTINES = ('update', 'manager')
REVIEWED_KEYS = ('shape', 'update_call', *UPDATE_GLOBALS, *MANAGER_GLOBALS, *UPDATE_RUNS, *MANAGER_RUNS, *UPDATE_POINTS,
                 *MANAGER_POINTS)


def fixture(binary, manifest_path, output):
    """strike_craft_speed.bin: b'SMTSCS01'; the routine count; per routine (update, manager): rva, size, bytes, the
    external count, then per external its kind (0 call, 1 jump, 2 rip, 3 gs), offset and target."""
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    reviewed = manifest['strike_craft_speed']
    found = main_discovery(binary)
    for key in REVIEWED_KEYS + FIXTURE_ROUTINES:
        if reviewed[key] != found[key]:
            raise SystemExit(f'strike_craft_speed.{key}: the reviewed manifest says {reviewed[key]}, the code {found[key]}')
    data = bytearray(b'SMTSCS01' + struct.pack('<I', len(FIXTURE_ROUTINES)))
    for name in FIXTURE_ROUTINES:
        r = reviewed[name]
        rva, size = int(r['rva'], 16), r['size']
        data += struct.pack('<QI', rva, size) + binary.read(rva, size) + struct.pack('<I', len(r['externals']))
        for e in r['externals']:
            data += struct.pack('<IIQ', KIND_CODES[e['kind']], int(e['offset'], 16), int(e['target'], 16))
    output.mkdir(parents=True, exist_ok=True)
    (output / 'strike_craft_speed.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='strike_craft_speed.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'strike_craft_speed_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print('Wrote strike_craft_speed.bin; game was not launched')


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
                  strike_craft_speed=main_discovery(binary))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    s = report['strike_craft_speed']
    print(f'update {s["update"]["rva"]}, manager {s["manager"]["rva"]}, serve {s["serve"]["site"]}; wrote {args.output}')


if __name__ == '__main__':
    main()
