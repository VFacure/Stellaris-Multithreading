"""Discovery report and test fixture for feature combat_skip_empty (bit 262144). Static only; the game is never launched.

    python tools/combat_skip_empty.py --exe <stellaris.exe> --expected-sha256 <hash> --output <report.json>
    python tools/combat_skip_empty.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json
                                      --output research/private/<id>

The idea is adopted from stellaris-engine-fixes by Anodarai (MIT, https://github.com/Anodarai/stellaris-engine-fixes,
`skip_empty_combat_entries`). The rules below are this project's own, checked on the executable:

- The micro update is the routine that calls UpdateShipParallel (render_cap.py's rule).
- The map insert is the one function the micro update calls as `lea rdx, [rbp+R] ... call F ; cmp byte [rbp+R+8], 0`.
  It is the static fleet id -> SCombatParticipants map's insert-or-find: it returns {entry, inserted} at R, and the
  caller only reads `inserted`.
- In the insert: `movsxd rdx, dword [rip+mask]` loads the hash mask; the entry count is the int 4 bytes before it, and
  `inc dword [rip+count]` must appear in the insert.
- The entry layout comes from the micro update's copy of a found entry: the first array's data and count
  (`mov r8, [rdi+d] ; mov r9d, [rdi+c]`), the last array's, and the 16-bit field (`movzx eax, word [rdi+t]`).
  Seven arrays 0x18 apart, count = data + 0xc, field = last count + 4.
- Both readers build an empty SCombatParticipants on a miss: the micro update's second fleet loop (`test rdi, rdi ;
  je`) and the ship range body (`cmp byte [rbx+4], 0xff ; je`). Their miss targets are listed as evidence.
- Every RIP reference to the map's 0x20 bytes lies in the insert, the micro update, UpdateShipParallel (which passes
  the map to the ship range body), or code outside any unwind entry (the static initialiser).

The fixture combat_skip_empty.bin holds the insert routine with its external references, from the reviewed manifest
only.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

import capstone

from binary_query import Binary
from code_patches import external_records, rip_users, routine_of, text_section
from extract_test_kernels import externals
from fleet_kernels import kernel_size
from render_cap import micro_update

FEATURE_BIT = 262144
ARRAYS = 7
ARRAY_STRIDE = 0x18
SLOT_SIZE = 0xc0
INSERTED_OFFSET = 8


def describe(binary, rva):
    size = kernel_size(binary, rva)
    code = binary.read(rva, size)
    return dict(rva=hex(rva), size=size, sha256=hashlib.sha256(code).hexdigest(),
                externals=[dict(kind=k, offset=hex(o), target=hex(t)) for k, o, t in externals(binary, code, rva)])


def instructions(binary, rva):
    size = kernel_size(binary, rva)
    return list(binary.cs.disasm(binary.read(rva, size), rva))


def find_insert(binary, tick):
    """The callee called with rdx = &result and followed by a test of the result's `inserted` byte."""
    code = instructions(binary, tick)
    found = {}
    for i, ins in enumerate(code):
        if ins.mnemonic != 'call' or ins.operands[0].type != capstone.CS_OP_IMM or i + 1 >= len(code):
            continue
        after = code[i + 1]
        if after.mnemonic != 'cmp' or not after.op_str.startswith('byte ptr [rbp + ') or not after.op_str.endswith('], 0'):
            continue
        flag = int(after.op_str[len('byte ptr [rbp + '):-len('], 0')], 16)
        for before in reversed(code[max(0, i - 4):i]):
            if before.mnemonic == 'lea' and before.op_str == f'rdx, [rbp + {flag - INSERTED_OFFSET:#x}]':
                found.setdefault(ins.operands[0].imm, []).append(ins.address)
    if len(found) != 1:
        raise SystemExit(f'combat map insert: {len(found)} candidate callees in the micro update (expected 1)')
    (insert, sites), = found.items()
    return insert, sites


def rip_target(ins):
    for op in ins.operands:
        if op.type == capstone.CS_OP_MEM and op.mem.base == capstone.x86.X86_REG_RIP:
            return ins.address + ins.size + op.mem.disp
    return None


def map_globals(binary, insert):
    code = instructions(binary, insert)
    masks = [rip_target(i) for i in code if i.mnemonic == 'movsxd' and i.op_str.startswith('rdx, dword ptr [rip')]
    if len(masks) != 1:
        raise SystemExit('combat map insert: the hash mask load is not unique')
    count = masks[0] - 4
    increments = [i for i in code if i.mnemonic == 'inc' and i.op_str.startswith('dword ptr [rip') and rip_target(i) == count]
    if not increments:
        raise SystemExit('combat map insert: no increment of the entry count')
    return count, masks[0]


def entry_layout(binary, tick):
    """Offsets of the first array's count, the last array's count and the 16-bit field, from the copy of an entry."""
    code = instructions(binary, tick)
    loads = []
    for i in range(len(code) - 1):
        a, b = code[i], code[i + 1]
        if a.mnemonic == 'mov' and a.op_str.startswith('r9d, dword ptr [rdi + ') and \
                b.mnemonic == 'mov' and b.op_str.startswith('r8, qword ptr [rdi + '):
            loads.append((int(a.op_str.split('+ ')[1].rstrip(']'), 16), int(b.op_str.split('+ ')[1].rstrip(']'), 16)))
    tails = [int(i.op_str.split('+ ')[1].rstrip(']'), 16) for i in code
             if i.mnemonic == 'movzx' and i.op_str.startswith('eax, word ptr [rdi + ')]
    if len(loads) != ARRAYS or len(tails) != 1:
        raise SystemExit(f'combat entry copy: {len(loads)} array copies and {len(tails)} 16-bit fields (expected {ARRAYS}, 1)')
    counts = [c for c, _ in loads]
    if any(c != d + 0xc for c, d in loads) or counts != [counts[0] + k * ARRAY_STRIDE for k in range(ARRAYS)] or \
            tails[0] != counts[-1] + 4:
        raise SystemExit('combat entry copy: unexpected layout')
    return counts[0], tails[0]


def miss_paths(binary, tick, body):
    """The branch each reader takes when the fleet has no entry."""
    found = []
    for rva, test in ((tick, 'rdi, rdi'), (body, None)):
        code = instructions(binary, rva)
        for i in range(len(code) - 1):
            a, b = code[i], code[i + 1]
            hit = (a.mnemonic == 'test' and a.op_str == test) if test else \
                (a.mnemonic == 'cmp' and a.op_str == 'byte ptr [rbx + 4], 0xff')
            if hit and b.mnemonic == 'je':
                found.append(dict(reader=hex(rva), branch=hex(b.address), empty_participants_built_at=hex(b.operands[0].imm)))
                break
        else:
            raise SystemExit(f'{rva:#x}: no miss branch found')
    return found


def map_users(binary, text_rva, text, base, routines):
    """Routines (by start) that reference the map; `routines` are (start, size) pairs that absorb their chained entries."""
    users = set()
    for target in range(base, base + 0x20, 4):
        for r, _, _ in rip_users(binary, text_rva, text, target):
            owner = next((start for start, size in routines if start <= r < start + size), None)
            if owner is not None:
                users.add(hex(owner))
            else:
                users.add(hex(routine_of(binary, r)[0]) if binary.enclosing(r) else 'outside any unwind entry')
    return sorted(users)


def fixture(binary, manifest_path, output):
    """combat_skip_empty.bin: b'SMTCSE01'; per routine (insert, micro_update): size, external count, the bytes, then
    (kind, offset, displacement offset, target) per external."""
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    data = bytearray(b'SMTCSE01')
    for name in ('insert', 'micro_update'):
        routine = manifest['combat_skip_empty'][name]
        rva, size = int(routine['rva'], 16), routine['size']
        code = binary.read(rva, size)
        if len(code) != size or hashlib.sha256(code).hexdigest() != routine['sha256']:
            raise SystemExit(f'{name}: bytes differ from the reviewed manifest')
        if externals(binary, code, rva) != [(e['kind'], int(e['offset'], 16), int(e['target'], 16)) for e in routine['externals']]:
            raise SystemExit(f'{name}: external references differ from the manifest')
        records = external_records(binary, code, rva)
        data += struct.pack('<II', size, len(records)) + code
        for kind, offset, disp, target in records:
            data += struct.pack('<IIIQ', kind, offset, disp, target)
    output.mkdir(parents=True, exist_ok=True)
    (output / 'combat_skip_empty.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='combat_skip_empty.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'combat_skip_empty_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print('Wrote combat_skip_empty.bin; game was not launched')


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
    tick = micro_update(binary, text_rva, text)
    insert, sites = find_insert(binary, tick)
    count, mask = map_globals(binary, insert)
    first_count, tail = entry_layout(binary, tick)
    # The ship range body: the callable UpdateShipParallel hands the map to (Balthazar's combat_no_copy routine).
    body = next((int(p['routine']['rva'], 16) for p in json.loads(
        (Path(__file__).resolve().parents[1] / 'research' / 'builds' / f'4_6_0_{binary.sha256[:8]}' / 'manifest.json')
        .read_text(encoding='utf-8')).get('code_patches', []) if p['feature'] == 'combat_no_copy'), None)
    if body is None:
        raise SystemExit('the ship range body is taken from the reviewed combat_no_copy patch; none found')
    report = dict(executable_sha256=binary.sha256, game_launched=False, status='discovery report, not a manifest',
                  combat_skip_empty=dict(
                      insert=describe(binary, insert), micro_update=describe(binary, tick),
                      insert_call_sites=[hex(s) for s in sites], count_rva=hex(count), mask_rva=hex(mask),
                      map_rva=hex(count - 0x10), first_count_offset=hex(first_count), array_stride=hex(ARRAY_STRIDE),
                      array_count=ARRAYS, tail_offset=hex(tail), inserted_offset=hex(INSERTED_OFFSET),
                      miss_paths=miss_paths(binary, tick, body), map_users=map_users(binary, text_rva, text, count - 0x10,
                                          [(r, kernel_size(binary, r)) for r in (insert, tick)])))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'insert {insert:#x} (called at {", ".join(hex(s) for s in sites)}), count {count:#x}, '
          f'layout +{first_count:#x}/+{tail:#x}; wrote {args.output}')


if __name__ == '__main__':
    main()
