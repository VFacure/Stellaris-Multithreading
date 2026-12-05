"""Discovery report and test fixture for feature aura_apply_skip. Static only; the game is never launched.

    python tools/aura_apply_skip.py --exe <stellaris.exe> --expected-sha256 <hash> --output <report.json>
    python tools/aura_apply_skip.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json
                                    --output research/private/<id>

Every micro update the aura dispatcher computes each fleet's auras in an engine parallel pass, into a table with one
slot per fleet, and then runs a serial loop over its fleets that calls the per-fleet apply with the fleet's slot. The
apply hashes the slot's three lists, stores each count and hash on the fleet, and only when a count, a hash or the
slot's last value differs from what the fleet holds does it walk the fleet's ships. For a fleet whose slot matches,
the apply stores the values the fleet already holds and returns. The feature checks every fleet on worker threads
before the loop, and the loop skips the apply for those fleets (src/aura_apply_skip.hpp).

Rules, checked on the executable:

- The dispatcher: the micro update's callee at DISPATCHER_CALL (the micro update is found as tools/ship_step_skip.py
  finds it); its instructions, with every global and callee replaced by its order of appearance, hash to
  DISPATCHER_SHAPE. The apply: the dispatcher's callee at APPLY_CALL (APPLY_SHAPE, its unwind entry and the entries
  chained to it). The hash: the apply's callee at each of HASH_CALLS (HASH_SHAPE). Its inner routine: the hash's
  callee at INNER_CALL (INNER_SHAPE). REVIEWED_LINES names the lines the layout was read from.
- The runs the mid-routine hooks replace are whole instructions, 5 to 16 bytes, do not move rsp, and no branch of the
  dispatcher lands inside one:
    prepare  `movsxd rax,[count] ; mov rbx,[list]`: the serial loop's set-up
    serve    `mov eax,[rcx+0x30] ; and eax,0xffffff ; imul rdx,rax,0x98`: the slot's index, before the apply call
- The no-op, proven on the instructions: with the last value equal (the branch at APPLY_VALUE_TEST not taken) and
  no list changed (the branch at APPLY_CHANGED_TEST taken), every instruction the apply can reach writes only its own
  stack and the fleet's six count and hash fields, and calls only the hash. The hash writes only its stack and calls
  only its inner routine, with two addresses on its stack; the inner routine writes only its stack and through those
  two addresses. So the workers may run the hash, and a fleet whose counts, hashes and last value match is left as
  it was by the apply.

The fixture aura_apply_skip.bin holds the dispatcher, the apply, the hash and its inner routine.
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
from ship_step_skip import (PASS_CALL, MICRO_SHAPE, anchor_users, callee_at, check_run, describe, direct_callers, extent,
                            routine)

DISPATCHER_SHAPE = '94bb78f0caa81c795851609f7f89c9a15b49c6615f9bc049f3fae62af447247b'
APPLY_SHAPE = '6739de193da5ccaba93cb81bf17a023fa406c651831d0d3bce814fce1c3f5200'
HASH_SHAPE = '68f262ac7ac5f3587a9d8f0866613f5ae8d9150564d2fadc5a1dc944d6d65353'
INNER_SHAPE = '3842bf9af8b60350ec25ca6f4679a927d255ff422c8d3e3f5b767b0f179935c9'

DISPATCHER_CALL = 0x972          # in the micro update
APPLY_CALL = 0x389               # in the dispatcher
HASH_CALLS = (0x43, 0x52, 0x87, 0x96, 0xd2, 0xe1)
INNER_CALL = 0x25
APPLY_VALUE_TEST = 0xfd          # `jne` taken when the slot's last value differs
APPLY_CHANGED_TEST = 0x102       # `je` taken when no list changed: straight to the epilogue
APPLY_FLEET_FIELDS = {0x1318, 0x131c, 0x1320, 0x1324, 0x1328, 0x132c}
DISPATCHER_RUNS = dict(prepare=(0x356, 14), serve=(0x373, 15))
DISPATCHER_POINTS = dict(loop=0x364, apply_call=0x382, after_apply=0x38e)
DISPATCHER_GLOBALS = dict(list_count_global='G12', list_global='G18', result_table_global='G28')

REVIEWED_LINES = (
    ('dispatcher', 0x356, 'movsxd rax, dword ptr [G12]'), ('dispatcher', 0x35d, 'mov rbx, qword ptr [G18]'),
    ('dispatcher', 0x364, 'lea rdi, [rbx + rax*8]'), ('dispatcher', 0x368, 'cmp rbx, rdi'),
    ('dispatcher', 0x36b, 'je +0x39e'), ('dispatcher', 0x370, 'mov rcx, qword ptr [rbx]'),
    ('dispatcher', 0x373, 'mov eax, dword ptr [rcx + 0x30]'), ('dispatcher', 0x376, 'and eax, 0xffffff'),
    ('dispatcher', 0x37b, 'imul rdx, rax, 0x98'), ('dispatcher', 0x382, 'add rdx, qword ptr [G28]'),
    ('dispatcher', 0x38e, 'add rbx, 8'), ('dispatcher', 0x392, 'cmp rbx, rdi'), ('dispatcher', 0x395, 'jne +0x370'),
    ('apply', 0x11, 'mov r9d, dword ptr [rdx + 0x14]'), ('apply', 0x15, 'mov rdi, rdx'),
    ('apply', 0x18, 'mov eax, dword ptr [rcx + 0x131c]'), ('apply', 0x1e, 'mov rsi, rcx'),
    ('apply', 0x21, 'mov rdx, qword ptr [rdx + 8]'), ('apply', 0x2a, 'mov dword ptr [rcx + 0x131c], r9d'),
    ('apply', 0x31, 'lea r8d, [r9*4]'), ('apply', 0x3e, 'xor ecx, ecx'), ('apply', 0x4a, 'mov ebx, dword ptr [rcx + 0x1318]'),
    ('apply', 0x5d, 'mov dword ptr [rsi + 0x1318], eax'), ('apply', 0x63, 'mov ecx, dword ptr [rdi + 0x44]'),
    ('apply', 0x66, 'mov eax, dword ptr [rsi + 0x1324]'), ('apply', 0x6c, 'mov rdx, qword ptr [rdi + 0x38]'),
    ('apply', 0x8e, 'mov ebx, dword ptr [rsi + 0x1320]'), ('apply', 0xa1, 'mov dword ptr [rsi + 0x1320], eax'),
    ('apply', 0xa7, 'or bpl, r14b'), ('apply', 0xaa, 'mov ecx, dword ptr [rdi + 0x74]'),
    ('apply', 0xad, 'mov eax, dword ptr [rsi + 0x132c]'), ('apply', 0xb3, 'mov rdx, qword ptr [rdi + 0x68]'),
    ('apply', 0xd9, 'mov ebx, dword ptr [rsi + 0x1328]'), ('apply', 0xeb, 'mov dword ptr [rsi + 0x1328], eax'),
    ('apply', 0xf1, 'mov eax, dword ptr [rdi + 0x90]'), ('apply', 0xf7, 'cmp eax, dword ptr [rsi + 0x1330]'),
    ('apply', 0xfd, 'jne +0x108'), ('apply', 0xff, 'or bl, bpl'), ('apply', 0x102, 'je +0x1af'),
    ('hash', 0x6, 'mov ebx, r8d'), ('hash', 0x9, 'mov dword ptr [rsp + 0x30], ecx'), ('hash', 0x18, 'mov r8, rdx'),
    ('hash', 0x1b, 'lea rcx, [rsp + 0x30]'), ('hash', 0x20, 'lea rdx, [rsp + 0x40]'),
    ('inner', 0x17, 'mov rsi, rdx'), ('inner', 0x23, 'mov r14, rcx'), ('inner', 0x127, 'mov dword ptr [r14], edi'),
    ('inner', 0x132, 'mov r14, qword ptr [rsp + 0x20]'), ('inner', 0x137, 'mov dword ptr [rsi], r10d'),
    ('inner', 0x13a, 'mov rsi, qword ptr [rsp + 0x10]'),
)


def writes(instruction):
    return [op for op in instruction.operands if op.type == capstone.CS_OP_MEM and op.access & capstone.CS_AC_WRITE]


def reach(begin, ins, forced):
    """Offsets reachable from the entry; `forced` maps a branch's offset to True (always taken) or False (never)."""
    by_offset = {i.address - begin: i for i in ins}
    end = ins[-1].address + ins[-1].size - begin
    reached, todo = set(), [0]
    while todo:
        offset = todo.pop()
        if offset in reached:
            continue
        if offset not in by_offset:
            raise SystemExit(f'+{offset:#x} is reached but is not an instruction')
        reached.add(offset)
        i = by_offset[offset]
        if i.mnemonic == 'ret':
            continue
        after = offset + i.size
        if i.mnemonic.startswith('j'):
            op = i.operands[0]
            if op.type != capstone.CS_OP_IMM or not 0 <= op.imm - begin < end:
                raise SystemExit(f'+{offset:#x}: a jump the proof cannot follow')
            take = forced.get(offset)
            if take is not False:
                todo.append(op.imm - begin)
            if i.mnemonic != 'jmp' and take is not True:
                todo.append(after)
            continue
        todo.append(after)
    return reached, by_offset


def prove(apply_, ains, hash_, hins, inner, iins):
    reached, by_offset = reach(apply_, ains, {APPLY_VALUE_TEST: False, APPLY_CHANGED_TEST: True})
    for offset in sorted(reached):
        i = by_offset[offset]
        if i.mnemonic == 'call' and offset not in HASH_CALLS:
            raise SystemExit(f'apply+{offset:#x}: a call on the unchanged path other than the hash')
        for op in writes(i):
            base, disp = op.mem.base, op.mem.disp
            if base != x86.X86_REG_RSP and not (base in (x86.X86_REG_RSI, x86.X86_REG_RCX) and disp in APPLY_FLEET_FIELDS):
                raise SystemExit(f'apply+{offset:#x}: a write on the unchanged path outside the stack and the fleet\'s six fields')
    for i in hins:
        if i.mnemonic == 'call' and i.address - hash_ != INNER_CALL:
            raise SystemExit(f'hash+{i.address - hash_:#x}: a call other than the inner routine')
        if any(op.mem.base != x86.X86_REG_RSP for op in writes(i)):
            raise SystemExit(f'hash+{i.address - hash_:#x}: a write outside the stack')
    for i in iins:
        if i.mnemonic in ('call', 'jmp') and i.operands[0].type != capstone.CS_OP_IMM or i.mnemonic == 'call':
            raise SystemExit(f'inner+{i.address - inner:#x}: a call or an indirect jump')
        if any(op.mem.base not in (x86.X86_REG_RSP, x86.X86_REG_R14, x86.X86_REG_RSI) for op in writes(i)):
            raise SystemExit(f'inner+{i.address - inner:#x}: a write outside the stack and its two argument addresses')
    return len(reached)


def main_discovery(binary):
    text_rva, text = text_section(binary)
    (pass_begin, _), = anchor_users(binary, text_rva, text)
    site, = direct_callers(binary, text_rva, text, pass_begin)
    micro = binary.enclosing(site)[0]
    if site - micro != PASS_CALL:
        raise SystemExit('micro update: the per-ship pass is not called where the review says')
    mlines, mnames, _ = routine(binary, micro, extent(binary, micro), MICRO_SHAPE, 'micro update')
    dispatcher = callee_at(mlines, mnames, DISPATCHER_CALL, 'micro')
    dispatcher_end = extent(binary, dispatcher)
    dlines, dnames, dins = routine(binary, dispatcher, dispatcher_end, DISPATCHER_SHAPE, 'aura dispatcher')
    apply_ = callee_at(dlines, dnames, APPLY_CALL, 'dispatcher')
    apply_end = extent(binary, apply_)
    alines, anames, ains = routine(binary, apply_, apply_end, APPLY_SHAPE, 'aura apply')
    hashes = {callee_at(alines, anames, offset, 'apply') for offset in HASH_CALLS}
    if len(hashes) != 1:
        raise SystemExit('apply: the six hash calls do not call one routine')
    hash_, = hashes
    hash_end = extent(binary, hash_)
    hlines, hnames, hins = routine(binary, hash_, hash_end, HASH_SHAPE, 'hash')
    inner = callee_at(hlines, hnames, INNER_CALL, 'hash')
    inner_end = extent(binary, inner)
    ilines, inames, iins = routine(binary, inner, inner_end, INNER_SHAPE, 'hash inner')
    tables = dict(dispatcher=dlines, apply=alines, hash=hlines, inner=ilines)
    for owner, offset, expected in REVIEWED_LINES:
        got = tables[owner].get(offset)
        if got != expected:
            raise SystemExit(f'{owner}+{offset:#x}: reviewed `{expected}`, found `{got}`')
    reached = prove(apply_, ains, hash_, hins, inner, iins)
    result = dict(dispatcher=describe(binary, dispatcher, dispatcher_end - dispatcher),
                  apply=describe(binary, apply_, apply_end - apply_), hash=describe(binary, hash_, hash_end - hash_),
                  inner=describe(binary, inner, inner_end - inner),
                  shape=dict(dispatcher=DISPATCHER_SHAPE, apply=APPLY_SHAPE, hash=HASH_SHAPE, inner=INNER_SHAPE),
                  dispatcher_call=hex(micro + DISPATCHER_CALL))
    for key, name in DISPATCHER_GLOBALS.items():
        result[key] = hex(dnames[name])
    for key, (offset, length) in DISPATCHER_RUNS.items():
        check_run(f'dispatcher.{key}', dispatcher, dlines, dins, offset, length)
        result[key] = dict(site=hex(dispatcher + offset), length=length,
                           original=binary.read(dispatcher + offset, length).hex())
    for key, offset in DISPATCHER_POINTS.items():
        if offset not in dlines:
            raise SystemExit(f'dispatcher.{key}: +{offset:#x} is not an instruction')
        result[key] = hex(dispatcher + offset)
    return result, reached


KIND_CODES = dict(call=0, jump=1, rip=2, gs=3)
FIXTURE_ROUTINES = ('dispatcher', 'apply', 'hash', 'inner')
REVIEWED_KEYS = ('shape', 'dispatcher_call', *DISPATCHER_GLOBALS, *DISPATCHER_RUNS, *DISPATCHER_POINTS)


def fixture(binary, manifest_path, output):
    """aura_apply_skip.bin: b'SMTAAS01'; the routine count; per routine (dispatcher, apply, hash, inner): rva, size,
    bytes, the external count, then per external its kind (0 call, 1 jump, 2 rip, 3 gs), offset and target."""
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    reviewed = manifest['aura_apply_skip']
    found, _ = main_discovery(binary)
    for key in REVIEWED_KEYS + FIXTURE_ROUTINES:
        if reviewed[key] != found[key]:
            raise SystemExit(f'aura_apply_skip.{key}: the reviewed manifest says {reviewed[key]}, the code {found[key]}')
    data = bytearray(b'SMTAAS01' + struct.pack('<I', len(FIXTURE_ROUTINES)))
    for name in FIXTURE_ROUTINES:
        r = reviewed[name]
        rva, size = int(r['rva'], 16), r['size']
        data += struct.pack('<QI', rva, size) + binary.read(rva, size) + struct.pack('<I', len(r['externals']))
        for e in r['externals']:
            data += struct.pack('<IIQ', KIND_CODES[e['kind']], int(e['offset'], 16), int(e['target'], 16))
    output.mkdir(parents=True, exist_ok=True)
    (output / 'aura_apply_skip.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='aura_apply_skip.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'aura_apply_skip_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print('Wrote aura_apply_skip.bin; game was not launched')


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
    result, reached = main_discovery(binary)
    report = dict(executable_sha256=binary.sha256, game_launched=False, status='discovery report, not a manifest',
                  aura_apply_skip=result)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'dispatcher {result["dispatcher"]["rva"]}, apply {result["apply"]["rva"]}, hash {result["hash"]["rva"]}, '
          f'prepare {result["prepare"]["site"]}, serve {result["serve"]["site"]}, unchanged path {reached} instructions; '
          f'wrote {args.output}')


if __name__ == '__main__':
    main()
