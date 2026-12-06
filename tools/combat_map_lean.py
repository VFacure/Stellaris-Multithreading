"""Discovery report, manifest section and test fixture for feature combat_map_lean. Static only; the game is never
launched.

    python tools/combat_map_lean.py --exe <stellaris.exe> --expected-sha256 <hash> --output <report.json>
    python tools/combat_map_lean.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json --write
    python tools/combat_map_lean.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json
                                    --output research/private/<id>

Each sub-tick the micro update keeps a map of fleet id -> combat participants (a hash map of 0xc0-byte slots): its third
fleet loop inserts a fleet's participants (combat_skip_empty leaves the empty ones out), and its fifth loop looks every
fleet up, copies the participants it finds out of the map (seven arrays) or builds an empty set, and hands that to the
fleet's missile update. The feature redirects two calls of the fifth loop (src/combat_map_lean.hpp): the lookup, which
answers "absent" from the set of fleet ids the insert was given since the map was last emptied and otherwise asks the
engine, and the missile update's call, which then gets the map's own participants instead of a copy.

Rules, checked on the executable:

- The micro update is found as tools/micro_prefetch.py finds it, has its reviewed shape, and REVIEWED_LINES are its
  fifth loop's instructions the feature relies on: the fleet's id handed to the lookup, the lookup's call, the end slot the
  loop computes from the map's fields, the copy and the empty set chosen by whether the lookup found the fleet, and the
  missile update called with the chosen set in rdx.
- The lookup routine has its reviewed shape (LOOKUP_SHAPE): the map's slot array at +8, its mask at +0x14, its longest
  probe at +0x18, slots of 0xc0 bytes with the probe distance at +4 and the key at +8; a miss returns the slot after the
  last a probe can reach, the end slot the loop compares with.
- The micro update's fifth loop is the lookup's only caller, and nothing takes the lookup's address.
- Every instruction that names the map (its object and its fields) lies in the micro update (its clear and its fifth
  loop), the per-ship pass (which hands the map to its parallel body, a reader), the insert (combat_skip_empty's, with its
  helpers), or a static initializer that only takes its address. So the keys in the map are always ids the insert was
  given, and after the fifth loop visits a fleet nothing reads the map until the next sub-tick empties it.
- The insert is called only from the micro update's third loop and from its own rehash.

The fixture combat_map_lean.bin holds the micro update and the lookup routine.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

import numpy as np

from binary_query import Binary
from code_patches import text_section
from fleet_prefetch import callee_at, reviewed
from ship_step_skip import MICRO_SHAPE, anchor_users, extent
from strike_craft_speed import describe, direct_callers

LOOKUP_CALL = 0xaf2     # in the micro update: the fifth loop's call of the lookup
MISSILE_CALL = 0xd92    # in the micro update: the fifth loop's call of the fleet's missile update
INSERT_CALL = 0x64f     # in the micro update: the third loop's call of the insert
LOOKUP_SHAPE = '2bdaf863f035b02e086d1860f6558d70c593b0c924196092dd26be6636485b95'   # the lookup, normalized
MAP_FIELDS = dict(G34=0x0, G25=0x8, G33=0x14, G65=0x18)   # the map object and the fields the fifth loop reads
REVIEWED_LINES = (
    # The fleet, its id handed to the lookup, the map and the iterator the lookup writes.
    (0xad6, 'mov eax, dword ptr [rbx + 0x30]'), (0xad9, 'mov dword ptr [rbp + 0x2b8], eax'),
    (0xadf, 'lea r8, [rbp + 0x2b8]'), (0xae6, 'lea rdx, [rsp + 0x40]'), (0xaeb, 'lea rcx, [G34]'),
    # The end slot: the slots + (longest probe + 1 + mask) * 0xc0, compared with the iterator; found -> its value at +0x10.
    (0xaf7, 'movzx r8d, byte ptr [G65]'), (0xaff, 'mov eax, dword ptr [G33]'), (0xb05, 'inc eax'),
    (0xb07, 'add eax, r8d'), (0xb0a, 'cdqe'), (0xb0c, 'lea rax, [rax + rax*2]'), (0xb10, 'shl rax, 6'),
    (0xb14, 'add rax, qword ptr [G25]'), (0xb1b, 'mov rcx, qword ptr [rsp + 0x40]'), (0xb20, 'cmp rcx, rax'),
    (0xb23, 'lea rdi, [rcx + 0x10]'), (0xb27, 'jne +0xb2c'), (0xb29, 'mov rdi, rsi'), (0xb2c, 'test rdi, rdi'),
    (0xb2f, 'je +0xca0'),
    # Not found: an empty set built on the stack, rdi pointing at it.
    (0xca0, 'xorps xmm0, xmm0'), (0xd6c, 'lea rdi, [rbp]'), (0xd75, 'mov dword ptr [rbp + 0x2c0], r14d'),
    # The strike craft manager, then the missile update with the chosen set.
    (0xd7c, 'lea rcx, [rbx + 0x930]'), (0xd88, 'lea rcx, [rbx + 0x910]'), (0xd8f, 'mov rdx, rdi'),
)
# The lookup routine, normalized (tools/fleet_prefetch.py, `normalized`): FNV-1a over the key's four bytes, the probe.
LOOKUP_LINES = (
    (0x5, 'movzx eax, byte ptr [r8]'), (0xc, 'xor eax, 0x811c9dc5'), (0x14, 'imul r9d, eax, 0x1000193'),
    (0x41, 'movsxd r9, dword ptr [rcx + 0x14]'), (0x50, 'and rcx, rax'), (0x53, 'lea rax, [rcx + rcx*2]'),
    (0x59, 'shl rax, 6'), (0x5d, 'add rax, qword ptr [rbx + 8]'), (0x61, 'cmp byte ptr [rax + 4], cl'),
    (0x70, 'cmp edx, dword ptr [rax + 8]'), (0x75, 'add rax, 0xc0'), (0x82, 'movzx eax, byte ptr [rbx + 0x18]'),
    (0x86, 'inc eax'), (0x88, 'add eax, r9d'), (0x8d, 'lea rcx, [rax + rax*2]'), (0x94, 'shl rcx, 6'),
    (0x98, 'add rcx, qword ptr [rbx + 8]'), (0x9c, 'mov qword ptr [r10], rcx'), (0xaa, 'mov qword ptr [r10], rax'),
)


def rip_references(binary, low, high):
    """Every RIP-relative instruction whose target lies in [low, high): (instruction rva, target, text)."""
    found = {}
    for section in binary.pe.sections:
        if not section.Characteristics & 0x20000000:
            continue
        code = section.get_data()
        va = section.VirtualAddress
        n = len(code) - 4
        raw = np.frombuffer(code, dtype=np.uint8)
        disp = (raw[0:n].astype(np.int64) | (raw[1:n + 1].astype(np.int64) << 8) |
                (raw[2:n + 2].astype(np.int64) << 16) | (raw[3:n + 3].astype(np.int64) << 24))
        disp = np.where(disp >= 2 ** 31, disp - 2 ** 32, disp)
        where = np.arange(n, dtype=np.int64) + va
        for immediate in (0, 1, 2, 4):
            target = where + 4 + immediate + disp
            for hit in np.nonzero((target >= low) & (target < high))[0]:
                p = int(hit)
                for back in range(1, 11):
                    start = p - back
                    if start < 0:
                        continue
                    ins = next(binary.cs.disasm(code[start:start + 16], va + start), None)
                    if ins is None or ins.address + ins.size != va + p + 4 + immediate or 'rip' not in ins.op_str:
                        continue
                    found.setdefault(ins.address, (int(target[hit]), f'{ins.mnemonic} {ins.op_str}'))
                    break
    return found


def root_of(binary):
    """Folds chained unwind entries (the routine's chunks) into their root routine: rva -> root."""
    roots = {}

    def root(begin, unwind, depth=0):
        raw = binary.read(unwind, 4)
        flags, count = raw[0] >> 3, raw[2]
        if flags & 4 and depth < 16:
            at = unwind + 4 + 2 * ((count + 1) & ~1)
            parent, _, parent_unwind = struct.unpack('<III', binary.read(at, 12))
            return root(parent, parent_unwind, depth + 1)
        return begin
    for entry in binary.pe.DIRECTORY_ENTRY_EXCEPTION:
        s = entry.struct
        roots[(s.BeginAddress, s.EndAddress)] = root(s.BeginAddress, s.UnwindData)

    def lookup(rva):
        span = binary.enclosing(rva)
        return roots.get(tuple(span)) if span else None
    return lookup


def main_discovery(binary):
    text_rva, text = text_section(binary)
    users = anchor_users(binary, text_rva, text)
    if len(users) != 1:
        raise SystemExit(f'per-ship pass: {len(users)} routines load the UpdateShipParallel string (expected 1)')
    (ship_pass, _), = users
    sites = direct_callers(binary, text_rva, text, ship_pass)
    if len(sites) != 1:
        raise SystemExit(f'per-ship pass: {len(sites)} direct callers (expected 1)')
    micro = binary.enclosing(sites[0])[0]
    micro_end = extent(binary, micro)
    lines, names, _ = reviewed(binary, micro, micro_end, MICRO_SHAPE, 'micro update')
    for offset, expected in REVIEWED_LINES:
        if lines.get(offset) != expected:
            raise SystemExit(f'micro+{offset:#x}: reviewed `{expected}`, found `{lines.get(offset)}`')
    lookup = callee_at(lines, names, LOOKUP_CALL, 'micro')
    missile = callee_at(lines, names, MISSILE_CALL, 'micro')
    insert = callee_at(lines, names, INSERT_CALL, 'micro')
    map_object = names['G34']
    for name, offset in MAP_FIELDS.items():
        if names[name] != map_object + offset:
            raise SystemExit(f'micro: {name} is {names[name]:#x}, expected the map +{offset:#x} ({map_object + offset:#x})')
    lookup_span = binary.enclosing(lookup)
    if not lookup_span or lookup_span[0] != lookup:
        raise SystemExit(f'lookup {lookup:#x}: not a routine of its own')
    lookup_lines, _, _ = reviewed(binary, lookup, lookup_span[1], LOOKUP_SHAPE, 'lookup')
    for offset, expected in LOOKUP_LINES:
        if lookup_lines.get(offset) != expected:
            raise SystemExit(f'lookup+{offset:#x}: reviewed `{expected}`, found `{lookup_lines.get(offset)}`')

    # Callers: the lookup only from the fifth loop, nothing takes its address; the insert from the third loop and itself.
    root = root_of(binary)
    callers = direct_callers(binary, text_rva, text, lookup)
    if callers != [micro + LOOKUP_CALL]:
        raise SystemExit(f'lookup: direct callers {[hex(c) for c in callers]}, expected only the fifth loop')
    if rip_references(binary, lookup, lookup + 1):
        raise SystemExit('lookup: an instruction takes its address')
    insert_root = root(insert)
    insert_callers = direct_callers(binary, text_rva, text, insert)
    others = [c for c in insert_callers if c != micro + INSERT_CALL and root(c) != insert_root]
    if micro + INSERT_CALL not in insert_callers or others:
        raise SystemExit(f'insert: callers {[hex(c) for c in insert_callers]}, expected the third loop and its own rehash')

    # Every instruction that names the map: the micro update, the per-ship pass, the insert, or a static initializer's lea.
    places = {}
    for rva, (target, text_of) in rip_references(binary, map_object, map_object + 0x20).items():
        owner = root(rva)
        if owner in (micro, ship_pass, insert_root):
            places[hex(owner)] = places.get(hex(owner), 0) + 1
        elif owner is None and target == map_object and text_of.startswith('lea '):
            places['static'] = places.get('static', 0) + 1
        else:
            raise SystemExit(f'{rva:#x} ({owner and hex(owner)}): `{text_of}` names the map outside the reviewed routines')
    if ship_pass not in [int(k, 16) for k in places if k != 'static']:
        raise SystemExit('the per-ship pass does not name the map: the reviewed reader is gone')
    result = dict(micro=describe(binary, micro, micro_end - micro), lookup=describe(binary, lookup, lookup_span[1] - lookup),
                  shape=dict(micro=MICRO_SHAPE, lookup=LOOKUP_SHAPE), lookup_call=hex(micro + LOOKUP_CALL), lookup_target=hex(lookup),
                  missile_call=hex(micro + MISSILE_CALL), missile_target=hex(missile), map_global=hex(map_object),
                  ship_pass=hex(ship_pass), insert=hex(insert), map_references=places)
    return result


KIND_CODES = dict(call=0, jump=1, rip=2, gs=3)
REVIEWED_KEYS = ('shape', 'lookup_call', 'lookup_target', 'missile_call', 'missile_target', 'map_global')
NOTE = ('Second mask word, bit 40. Each sub-tick the micro update (MICRO) inserts the participants of each fleet in '
        'combat into a map (combat_skip_empty leaves empty ones out) and, in its fifth loop, looks every fleet up, '
        'copies what it finds (seven arrays) or builds an empty set, and hands that to the fleet\'s missile update. The '
        'lookup\'s call (LOOKUP_CALL) answers "absent" from the fleet indices the insert was given since the map was last '
        'emptied, and otherwise asks the engine; the missile update\'s call (MISSILE_CALL) then gets the map\'s own '
        'participants in rdx instead of a copy (the loop builds only the empty set). Nothing reads the map after the loop '
        'visits a fleet until the next sub-tick empties it. Needs combat_skip_empty. Off by default until its first bench. '
        'Proof: tests/combat_map_lean_test.cpp, discovery: tools/combat_map_lean.py.')


def write_manifest(binary, manifest_path):
    raw = manifest_path.read_bytes().decode('utf-8')
    manifest = json.loads(raw)
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    found = main_discovery(binary)
    manifest['combat_map_lean'] = found
    note = NOTE
    for key, value in (('LOOKUP_CALL', found['lookup_call']), ('MISSILE_CALL', found['missile_call']),
                       ('(MICRO)', f'({found["micro"]["rva"]})')):
        note = note.replace(key, value)
    manifest['features']['combat_map_lean'] = dict(bit=2**40, word=2, state='standalone passed', note=note)
    text = json.dumps(manifest, indent=2) + '\n'
    if '\r\n' in raw:
        text = text.replace('\n', '\r\n')
    manifest_path.write_bytes(text.encode('utf-8'))
    print(f'{manifest_path}: combat_map_lean written (micro {found["micro"]["rva"]}, lookup call {found["lookup_call"]}, '
          f'missile call {found["missile_call"]}, map {found["map_global"]})')


def fixture(binary, manifest_path, output):
    """combat_map_lean.bin: b'SMTCML01'; the routine count (2); per routine its rva, size, bytes, the external count,
    then per external its kind (0 call, 1 jump, 2 rip, 3 gs), offset and target. The micro update first, the lookup."""
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    stored = manifest['combat_map_lean']
    found = main_discovery(binary)
    for key in REVIEWED_KEYS + ('micro', 'lookup'):
        if stored[key] != found[key]:
            raise SystemExit(f'combat_map_lean.{key}: the reviewed manifest says {stored[key]}, the code {found[key]}')
    data = bytearray(b'SMTCML01' + struct.pack('<I', 2))
    for name in ('micro', 'lookup'):
        r = stored[name]
        rva, size = int(r['rva'], 16), r['size']
        data += struct.pack('<QI', rva, size) + binary.read(rva, size) + struct.pack('<I', len(r['externals']))
        for e in r['externals']:
            data += struct.pack('<IIQ', KIND_CODES[e['kind']], int(e['offset'], 16), int(e['target'], 16))
    output.mkdir(parents=True, exist_ok=True)
    (output / 'combat_map_lean.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='combat_map_lean.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'combat_map_lean_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print('Wrote combat_map_lean.bin; game was not launched')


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
                  combat_map_lean=result)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'micro {result["micro"]["rva"]}, lookup {result["lookup_target"]} called at {result["lookup_call"]}, missile '
          f'{result["missile_target"]} at {result["missile_call"]}, map {result["map_global"]}, references '
          f'{result["map_references"]}; wrote {args.output}')


if __name__ == '__main__':
    main()
