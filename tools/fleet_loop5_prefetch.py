"""Discovery report, manifest section and test fixture for feature fleet_loop5_prefetch. Static only; the game is never
launched.

    python tools/fleet_loop5_prefetch.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json --output <report.json>
    python tools/fleet_loop5_prefetch.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json --write
    python tools/fleet_loop5_prefetch.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json --output research/private/<id>

The micro update's fifth fleet loop finds each fleet of the fleet id list in the fleet table before it looks the fleet
up in the combat map. The feature redirects that lookup call through a relay that asks for the next fleets' slots and
id lines and jumps on (src/fleet_loop5_prefetch.hpp). The call is the one combat_map_lean redirects: the two share one
write, its target chosen once from both settings.

Rules, checked on the executable:

- The micro update is the one tools/fleet_prefetch.py finds (the per-ship pass's one caller), of its reviewed shape
  (ship_step_skip's MICRO_SHAPE).
- REVIEWED_LINES are the fifth loop's instructions the relay relies on: the count in r12, the place in r15, the list
  read as [list + r15*4], the table lookup (slots at +0x18, capacity at +0x20, the object at +8 of 16-byte slots, the
  fleet's id at +0x30), the lookup call, and the step. GLOBALS: the table and the list globals it reads, the same as
  fleet_prefetch's section names (the third loop's).
- In the loop body no instruction writes r15 or r12 except the step, the body does not move rsp, and no branch leaves
  it; its calls are to routines that keep them (the x64 calling convention).
- The lookup call is a direct `call rel32` to combat_map_lean's lookup when that section is present.

The fixture fleet_loop5_prefetch.bin holds the micro update.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

from capstone import x86

from binary_query import Binary
from code_patches import text_section
from fleet_prefetch import callee_at, prove_registers, reviewed
from ship_step_skip import MICRO_SHAPE, anchor_users, extent
from strike_craft_speed import describe, direct_callers

LOOKUP_CALL = 0xaf2             # in the micro update: the fifth loop's call of the combat map's lookup
LOOP = (0xa92, 0xfa0)           # the loop's body: its head to the instruction after its back edge
STEP = 0xf94                    # inc r15
GLOBALS = dict(fleet_table=0xa92, fleet_list=0xa9e)
REVIEWED_LINES = (
    (0xa82, 'test r12, r12'), (0xaa5, 'mov r8d, dword ptr [rax + r15*4]'), (0xaac, 'and eax, 0xffffff'),
    (0xab1, 'cmp eax, dword ptr [rdx + 0x20]'), (0xabb, 'mov rax, qword ptr [rdx + 0x18]'),
    (0xabf, 'mov rbx, qword ptr [rax + rcx*8 + 8]'), (0xac9, 'cmp dword ptr [rbx + 0x30], r8d'),
    (0xad6, 'mov eax, dword ptr [rbx + 0x30]'), (0xf94, 'inc r15'), (0xf97, 'cmp r15, r12'), (0xf9a, 'jl +0xa92'),
)
R15 = {x86.X86_REG_R15, x86.X86_REG_R15D, x86.X86_REG_R15W, x86.X86_REG_R15B}
R12 = {x86.X86_REG_R12, x86.X86_REG_R12D, x86.X86_REG_R12W, x86.X86_REG_R12B}


def global_read(binary, begin, offset):
    ins = next(binary.cs.disasm(binary.read(begin + offset, 16), begin + offset))
    for op in ins.operands:
        if op.type == x86.X86_OP_MEM and op.mem.base == x86.X86_REG_RIP:
            return ins.address + ins.size + op.mem.disp
    raise SystemExit(f'micro+{offset:#x}: `{ins.mnemonic} {ins.op_str}` reads no global')


def main_discovery(binary, manifest):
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
    lines, names, ins = reviewed(binary, micro, micro_end, MICRO_SHAPE, 'micro update')
    for offset, expected in REVIEWED_LINES:
        if lines.get(offset) != expected:
            raise SystemExit(f'micro+{offset:#x}: reviewed `{expected}`, found `{lines.get(offset)}`')
    found = {key: global_read(binary, micro, offset) for key, offset in GLOBALS.items()}
    fp = manifest.get('fleet_prefetch')
    if fp:
        for key in GLOBALS:
            if found[key] != int(fp[f'{key}_global'], 16):
                raise SystemExit(f'micro+{GLOBALS[key]:#x}: reads {found[key]:#x}, not fleet_prefetch.{key}_global')
    target = callee_at(lines, names, LOOKUP_CALL, 'micro')
    cml = manifest.get('combat_map_lean')
    if cml and (int(cml['lookup_call'], 16) != micro + LOOKUP_CALL or int(cml['lookup_target'], 16) != target):
        raise SystemExit('the fifth loop\'s lookup call is not the one combat_map_lean names')
    checked = prove_registers('micro update (fifth loop)', micro, ins, LOOP, R15, R12, set(), STEP)
    return dict(micro=describe(binary, micro, micro_end - micro), lookup_call=hex(micro + LOOKUP_CALL),
                lookup_target=hex(target), fleet_list_global=hex(found['fleet_list']),
                fleet_table_global=hex(found['fleet_table']), loop_instructions=checked)


REVIEWED_KEYS = ('lookup_call', 'lookup_target', 'fleet_list_global', 'fleet_table_global')
KIND_CODES = dict(call=0, jump=1, rip=2, gs=3)
NOTE = ('Second mask word, bit 13. Ten times a game day the micro update\'s fifth fleet loop finds each listed fleet in '
        'the fleet table (its slot, then its id at +0x30) before looking it up in the combat map (LOOKUP_CALL); in bench run '
        'O the main thread waited about 2.3 ms a game day on those two loads. The lookup call goes through a relay that '
        'keeps every argument register and the stack, asks for the slot two fleets ahead and the id line one fleet ahead '
        '(checked by its id), and jumps on: to the engine\'s lookup, or to combat_map_lean\'s when both are on (one write '
        'at the shared site, its target chosen once). Prefetches change no memory. Off by default until its first bench. '
        'Proof: tests/fleet_loop5_prefetch_test.cpp, discovery: tools/fleet_loop5_prefetch.py.')


def write_manifest(binary, manifest_path):
    raw = manifest_path.read_bytes().decode('utf-8')
    manifest = json.loads(raw)
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    found = main_discovery(binary, manifest)
    manifest['fleet_loop5_prefetch'] = found
    manifest['features']['fleet_loop5_prefetch'] = dict(bit=2**13, word=2, state='standalone passed',
                                                         note=NOTE.replace('LOOKUP_CALL', found['lookup_call']))
    text = json.dumps(manifest, indent=2) + '\n'
    if '\r\n' in raw:
        text = text.replace('\n', '\r\n')
    manifest_path.write_bytes(text.encode('utf-8'))
    print(f'{manifest_path}: fleet_loop5_prefetch written (micro {found["micro"]["rva"]}, lookup call {found["lookup_call"]}, '
          f'{found["loop_instructions"]} instructions)')


def fixture(binary, manifest_path, output):
    """fleet_loop5_prefetch.bin: b'SMTFL501'; the routine count (1); the micro update's rva, size, bytes, the external
    count, then per external its kind (0 call, 1 jump, 2 rip, 3 gs), offset and target."""
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    stored = manifest['fleet_loop5_prefetch']
    found = main_discovery(binary, manifest)
    for key in REVIEWED_KEYS + ('micro',):
        if stored[key] != found[key]:
            raise SystemExit(f'fleet_loop5_prefetch.{key}: the reviewed manifest says {stored[key]}, the code {found[key]}')
    data = bytearray(b'SMTFL501' + struct.pack('<I', 1))
    r = stored['micro']
    rva, size = int(r['rva'], 16), r['size']
    data += struct.pack('<QI', rva, size) + binary.read(rva, size) + struct.pack('<I', len(r['externals']))
    for e in r['externals']:
        data += struct.pack('<IIQ', KIND_CODES[e['kind']], int(e['offset'], 16), int(e['target'], 16))
    output.mkdir(parents=True, exist_ok=True)
    (output / 'fleet_loop5_prefetch.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='fleet_loop5_prefetch.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'fleet_loop5_prefetch_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print('Wrote fleet_loop5_prefetch.bin; game was not launched')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', required=True)
    parser.add_argument('--fixture', type=Path)
    parser.add_argument('--manifest', type=Path)
    parser.add_argument('--write', action='store_true')
    parser.add_argument('--output', type=Path)
    args = parser.parse_args()
    source = args.fixture or args.manifest
    if not source:
        parser.error('supply --manifest or --fixture')
    expected = json.loads(source.read_text(encoding='utf-8'))['executable']['sha256']
    try:
        binary = Binary(args.exe, expected_sha256=expected)
    except ValueError as error:
        raise SystemExit(str(error))
    if args.fixture:
        if not args.output:
            parser.error('--fixture needs --output')
        fixture(binary, args.fixture, args.output)
        return
    if args.write:
        write_manifest(binary, args.manifest)
        return
    result = main_discovery(binary, json.loads(args.manifest.read_text(encoding='utf-8')))
    if not args.output:
        parser.error('--output is required for a discovery report')
    report = dict(executable_sha256=binary.sha256, game_launched=False, status='discovery report, not a manifest',
                  fleet_loop5_prefetch=result)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'micro {result["micro"]["rva"]}, lookup call {result["lookup_call"]} -> {result["lookup_target"]}, list '
          f'{result["fleet_list_global"]}, table {result["fleet_table_global"]}, loop {result["loop_instructions"]} '
          f'instructions; wrote {args.output}')


if __name__ == '__main__':
    main()
