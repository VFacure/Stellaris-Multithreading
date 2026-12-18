"""Discovery report, manifest section and test fixture for feature daily_ship_prefetch. Static only; the game is never
launched.

    python tools/daily_ship_prefetch.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json --output <report.json>
    python tools/daily_ship_prefetch.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json --write
    python tools/daily_ship_prefetch.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json
                                        --output research/private/<id>

Once a game day the daily update walks every ship of the game state and calls the ship's serial daily update for it, on
the main thread. The feature redirects that call through a relay that keeps every argument register and the stack, asks
for the lines the next ships' updates read (the ship, its fleet, the fleet's combat part, its owner country), and jumps
to the engine's routine (src/daily_ship_prefetch.hpp).

Rules, checked on the executable:

- The serial ship update is the routine holding the reviewed manifest's chunk (fleet_hibernate.serial_update, which
  tools/fleet_hibernate.py proves); it has one direct caller, and the routine holding that call is the daily update, of its reviewed shape
  whose ship loop has a reviewed shape (LOOP_SHAPES: every register, offset and constant fixed; only the globals
  and callees may differ between builds; the rest of the routine is checked by its hash alone).
- REVIEWED_LINES are the ship loop's instructions the relay relies on: its place in rdi and count in r12, the list at
  [rbp + 0x4c0], the ship table lookup (slots at +0x18, capacity at +0x20, the object at +8 of 16-byte slots, the ship's
  id at +0x18), the call of the ship update with the ship in rcx, the dead test on the ship's +0x40 part, and the step.
- In the loop body no instruction writes rdi, r12 or rbp except the loop's own step, the body does not move rsp, and no
  branch leaves it; its calls are to engine routines, which keep them (the x64 calling convention).
- The redirected site is a direct `call rel32`, decoded as an instruction of the loop.

The fixture daily_ship_prefetch.bin holds the daily update.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

from capstone import x86

from binary_query import Binary
from code_patches import text_section
from fleet_prefetch import callee_at, prove_registers, reviewed, shape
from combat_map_lean import root_of
from strike_craft_speed import describe, direct_callers

# The ship loop's instructions, normalized, from 0x6b before the call to 0x8b after it (the rest of the daily update
# differs between builds). Each reviewed loop shape, with the dead test's call in it: the part at the ship's +0x40
# asked through its vtable. The relay never calls it; the loop's other instructions are the same on every build.
LOOP_SHAPES = {
    '66ef1f98f23be2af7a31ed8d5b04e4c91cd1bd1fc5205bc9b5daaa5cfa0e0023': 'call qword ptr [rax + 0x318]',  # 4.6.0, 4.6.1
    # 4.6.2: the part's class lost two virtuals before the dead test, so its slot is 0x10 lower.
    '75b0168e85932640f3e62fc3bdfa598b1bfc6a22a218cfc593ce7f4eb8dcca4e': 'call qword ptr [rax + 0x308]',
}
DEAD_TEST = 0x29a4
LOOP_REGION = (0x2998 - 0x6b, 0x2998 + 0x8b)
SHIP_CALL = 0x2998          # in the daily update: the ship loop's call of the ship's serial update
SHIP_LOOP = (0x2940, 0x2a29)  # the loop's body, from its head to the instruction after its back edge
STEP = 0x2a1d               # the loop's own step of its place
REVIEWED_LINES = (
    (0x292d, 'test r12, r12'), (0x2930, 'jle +0x2a29'), (0x2936, 'mov rdi, r15'),
    (0x2940, 'mov rdx, qword ptr [G182]'), (0x294c, 'mov rax, qword ptr [rbp + 0x4c0]'),
    (0x2953, 'mov r8d, dword ptr [rax + rdi*4]'), (0x295a, 'and eax, 0xffffff'), (0x295f, 'cmp eax, dword ptr [rdx + 0x20]'),
    (0x2966, 'add rcx, rcx'), (0x2969, 'mov rax, qword ptr [rdx + 0x18]'), (0x296d, 'mov rbx, qword ptr [rax + rcx*8 + 8]'),
    (0x2977, 'cmp dword ptr [rbx + 0x18], r8d'), (0x2995, 'mov rcx, rbx'), (0x299d, 'lea rcx, [rbx + 0x40]'),
    (0x2a1b, 'inc esi'), (0x2a1d, 'inc rdi'), (0x2a20, 'cmp rdi, r12'),
    (0x2a23, 'jl +0x2940'),
)
RDI = {x86.X86_REG_RDI, x86.X86_REG_EDI, x86.X86_REG_DI, x86.X86_REG_DIL}
R12 = {x86.X86_REG_R12, x86.X86_REG_R12D, x86.X86_REG_R12W, x86.X86_REG_R12B}
RBP = {x86.X86_REG_RBP, x86.X86_REG_EBP, x86.X86_REG_BP, x86.X86_REG_BPL}


def main_discovery(binary, manifest):
    # The manifest names the chunk of the ship update that calls the repair core; the routine is that chunk's root.
    serial = root_of(binary)(int(manifest['fleet_hibernate']['serial_update']['rva'], 16))
    if serial is None:
        raise SystemExit('serial ship update: no routine holds the reviewed chunk')
    text_rva, text = text_section(binary)
    callers = direct_callers(binary, text_rva, text, serial)
    if len(callers) != 1:
        raise SystemExit(f'serial ship update {serial:#x}: {len(callers)} direct callers (expected 1)')
    span = binary.enclosing(callers[0])
    day = span[0]
    lines, names, ins = reviewed(binary, day, span[1], None, 'daily update')
    region = {o - SHIP_CALL: text for o, text in lines.items() if LOOP_REGION[0] <= o <= LOOP_REGION[1]}
    if shape(region) not in LOOP_SHAPES:
        raise SystemExit(f'daily update: its ship loop does not have the reviewed shape ({shape(region)})')
    if callers[0] != day + SHIP_CALL:
        raise SystemExit(f'daily update: the ship update is called at +{callers[0] - day:#x}, reviewed +{SHIP_CALL:#x}')
    for offset, expected in REVIEWED_LINES + ((DEAD_TEST, LOOP_SHAPES[shape(region)]),):
        if lines.get(offset) != expected:
            raise SystemExit(f'day+{offset:#x}: reviewed `{expected}`, found `{lines.get(offset)}`')
    target = callee_at(lines, names, SHIP_CALL, 'day')
    if target != serial:
        raise SystemExit(f'day+{SHIP_CALL:#x}: calls {target:#x}, not the serial ship update')
    checked = prove_registers('daily update (ship loop)', day, ins, SHIP_LOOP, RDI, R12, RBP, STEP)
    return dict(day=describe(binary, day, span[1] - day), shape=dict(ship_loop=shape(region)), ship_call=hex(day + SHIP_CALL),
                ship_target=hex(serial), ship_table_global=hex(names['G182']), loop_instructions=checked)


KIND_CODES = dict(call=0, jump=1, rip=2, gs=3)
REVIEWED_KEYS = ('shape', 'ship_call', 'ship_target', 'ship_table_global')
NOTE = ('Second mask word, bit 41. Once a game day the daily update (DAY) walks every ship and calls its serial daily update '
        '(SHIP_CALL), on the main thread; the update and its repair core (behind fleet_hibernate\'s sleep test) wait on '
        'the ship\'s flags line, its fleet, the fleet\'s combat part and the owner country. The call goes through a relay '
        'that keeps every argument register and the stack, asks for those lines one to six ships ahead (each stage '
        'resolving its ship, fleet and country through the tables at that moment), and jumps to the update. Prefetches '
        'change no memory, so the loop runs as the engine\'s. Off by default until its first bench. Proof: '
        'tests/daily_ship_prefetch_test.cpp, discovery: tools/daily_ship_prefetch.py.')


def write_manifest(binary, manifest_path):
    raw = manifest_path.read_bytes().decode('utf-8')
    manifest = json.loads(raw)
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    found = main_discovery(binary, manifest)
    manifest['daily_ship_prefetch'] = found
    note = NOTE.replace('SHIP_CALL', found['ship_call']).replace('(DAY)', f'({found["day"]["rva"]})')
    manifest['features']['daily_ship_prefetch'] = dict(bit=2**41, word=2, state='standalone passed', note=note)
    text = json.dumps(manifest, indent=2) + '\n'
    if '\r\n' in raw:
        text = text.replace('\n', '\r\n')
    manifest_path.write_bytes(text.encode('utf-8'))
    print(f'{manifest_path}: daily_ship_prefetch written (day {found["day"]["rva"]}, ship call {found["ship_call"]})')


def fixture(binary, manifest_path, output):
    """daily_ship_prefetch.bin: b'SMTDSP01'; the routine count (1); the daily update's rva, size, bytes, the external
    count, then per external its kind (0 call, 1 jump, 2 rip, 3 gs), offset and target."""
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    stored = manifest['daily_ship_prefetch']
    found = main_discovery(binary, manifest)
    for key in REVIEWED_KEYS + ('day',):
        if stored[key] != found[key]:
            raise SystemExit(f'daily_ship_prefetch.{key}: the reviewed manifest says {stored[key]}, the code {found[key]}')
    data = bytearray(b'SMTDSP01' + struct.pack('<I', 1))
    r = stored['day']
    rva, size = int(r['rva'], 16), r['size']
    data += struct.pack('<QI', rva, size) + binary.read(rva, size) + struct.pack('<I', len(r['externals']))
    for e in r['externals']:
        data += struct.pack('<IIQ', KIND_CODES[e['kind']], int(e['offset'], 16), int(e['target'], 16))
    output.mkdir(parents=True, exist_ok=True)
    (output / 'daily_ship_prefetch.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='daily_ship_prefetch.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'daily_ship_prefetch_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print('Wrote daily_ship_prefetch.bin; game was not launched')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', required=True)
    parser.add_argument('--fixture', type=Path)
    parser.add_argument('--manifest', type=Path, help='the reviewed manifest (its fleet_hibernate section names the ship update)')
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
                  daily_ship_prefetch=result)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'day {result["day"]["rva"]}, ship call {result["ship_call"]} -> {result["ship_target"]}, ship table '
          f'{result["ship_table_global"]}, loop {result["loop_instructions"]} instructions; wrote {args.output}')


if __name__ == '__main__':
    main()
