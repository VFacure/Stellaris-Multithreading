"""Discovery report, manifest section and test fixture for feature micro_prefetch. Static only; the game is never
launched.

    python tools/micro_prefetch.py --exe <stellaris.exe> --expected-sha256 <hash> --output <report.json>
    python tools/micro_prefetch.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json --write
    python tools/micro_prefetch.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json
                                   --output research/private/<id>

Ten times a game day the micro update runs, on the main thread, loops over every fleet and every ship that mostly wait
on memory. The feature redirects two of their calls through relays that keep every argument register and the stack, ask
for the lines the loop will read a few items later, and jump to the engine's routine (src/micro_prefetch.hpp): the
engagement loop's call of the engagement update, and the alive ship list loop's call of its push. Its third part, in the
ship loop, rides on ship_step_skip's serve run and reads the walk's own entries; it needs nothing of this tool.

Rules, checked on the executable:

- The micro update is found as tools/ship_step_skip.py finds it and has its reviewed shape (every register, offset and
  constant fixed; only the globals and callees differ between builds).
- REVIEWED_LINES names the instructions the relays rely on, and each is compared: the loops' index and count (cursor and
  end), the fleet id list, the fleet and ship tables and their lookups, and the fields whose lines are asked for.
- The registers the relays read hold the loop's values at the call: in each loop body no instruction writes them except
  the loop's own step, the body does not move rsp, no branch leaves it, and its calls are to engine routines, which keep
  them (the x64 calling convention).
- Each redirected site is a direct `call rel32`, decoded as an instruction of its loop.

The fixture micro_prefetch.bin holds the micro update.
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

ENGAGE_CALL = 0x2c4    # in the micro update: the engagement loop's call of the engagement update
ALIVE_CALL = 0x95f     # in the micro update: the alive ship list loop's call of the push
ENGAGE_LOOP = (0x240, 0x2d5)   # the engagement loop's body, from its head to the instruction after its back edge
ALIVE_LOOP = (0x902, 0x96d)    # the alive list loop's body, likewise
MICRO_GLOBALS = dict(fleet_list_global='G8', fleet_table_global='G18', ship_table_global='G56')

# The lines the layout in src/micro_prefetch.hpp was read from: (offset in the micro update, normalized instruction).
REVIEWED_LINES = (
    # The engagement loop: index rdi from rsi, count r15, the fleet id list, the fleet table lookup, the fields it reads.
    (0x227, 'mov rdi, rsi'), (0x22a, 'mov qword ptr [rsp + 0x40], r15'), (0x22f, 'test r15d, r15d'),
    (0x240, 'mov rdx, qword ptr [G18]'), (0x24c, 'mov rax, qword ptr [G8]'), (0x253, 'mov r8d, dword ptr [rax + rdi*4]'),
    (0x25a, 'and eax, 0xffffff'), (0x25f, 'cmp eax, dword ptr [rdx + 0x20]'), (0x266, 'add rcx, rcx'),
    (0x269, 'mov rax, qword ptr [rdx + 0x18]'), (0x26d, 'mov rbx, qword ptr [rax + rcx*8 + 8]'),
    (0x277, 'cmp dword ptr [rbx + 0x30], r8d'), (0x284, 'lea rcx, [rbx + 0x18]'), (0x28b, 'call qword ptr [rax + 0x20]'),
    (0x292, 'mov eax, dword ptr [rbx + 0x1268]'), (0x29f, 'mov eax, dword ptr [rbx + 0x32c]'),
    (0x2a9, 'sub eax, dword ptr [rbx + 0x1340]'), (0x2af, 'mov ecx, dword ptr [rbx + 0x134c]'),
    (0x2bd, 'lea rcx, [rbx + 0x798]'), (0x2c9, 'inc rdi'), (0x2cc, 'cmp rdi, r15'), (0x2cf, 'jl +0x240'),
    # The alive list loop: cursor rdi over the game state's ship ids, end r15, the ship table lookup, the push.
    (0x8eb, 'mov rdi, qword ptr [r13 + 0x338]'), (0x8f2, 'movsxd rax, dword ptr [r13 + 0x344]'),
    (0x8f9, 'lea r15, [rdi + rax*4]'), (0x902, 'mov eax, dword ptr [rdi]'), (0x904, 'mov r8, qword ptr [G56]'),
    (0x912, 'and ecx, 0xffffff'), (0x918, 'cmp ecx, dword ptr [r8 + 0x20]'), (0x920, 'add rdx, rdx'),
    (0x923, 'mov rcx, qword ptr [r8 + 0x18]'), (0x927, 'mov rbx, qword ptr [rcx + rdx*8 + 8]'),
    (0x931, 'cmp dword ptr [rbx + 0x18], eax'), (0x93d, 'mov rax, qword ptr [rbx]'), (0x943, 'call qword ptr [rax + 0x20]'),
    (0x964, 'add rdi, 4'), (0x968, 'cmp rdi, r15'), (0x96b, 'jne +0x902'),
)
RDI = {x86.X86_REG_RDI, x86.X86_REG_EDI, x86.X86_REG_DI, x86.X86_REG_DIL}
R15 = {x86.X86_REG_R15, x86.X86_REG_R15D, x86.X86_REG_R15W, x86.X86_REG_R15B}
# What each relay reads: its loop, the index (cursor) and count (end) registers, and the loop's own step of the index.
LOOPS = dict(engage=(ENGAGE_LOOP, RDI, R15, 0x2c9), alive=(ALIVE_LOOP, RDI, R15, 0x964))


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
    lines, names, ins = reviewed(binary, micro, micro_end, MICRO_SHAPE, 'micro update')
    for offset, expected in REVIEWED_LINES:
        got = lines.get(offset)
        if got != expected:
            raise SystemExit(f'micro+{offset:#x}: reviewed `{expected}`, found `{got}`')
    engage = callee_at(lines, names, ENGAGE_CALL, 'micro')
    alive = callee_at(lines, names, ALIVE_CALL, 'micro')
    body = {}
    for label, (loop, index, count, step) in LOOPS.items():
        body[label] = prove_registers(f'micro ({label} loop)', micro, ins, loop, index, count, set(), step)
    result = dict(micro=describe(binary, micro, micro_end - micro), shape=dict(micro=MICRO_SHAPE),
                  engage_call=hex(micro + ENGAGE_CALL), engage_target=hex(engage),
                  alive_call=hex(micro + ALIVE_CALL), alive_target=hex(alive),
                  loop_instructions=dict(engage=body['engage'], alive=body['alive']))
    for key, name in MICRO_GLOBALS.items():
        result[key] = hex(names[name])
    return result


KIND_CODES = dict(call=0, jump=1, rip=2, gs=3)
REVIEWED_KEYS = ('shape', 'engage_call', 'engage_target', 'alive_call', 'alive_target', *MICRO_GLOBALS)
NOTE = ('Second mask word, bit 62. The micro update (MICRO) runs serial loops over every fleet and ship on the main '
        'thread that mostly wait on memory. Its engagement loop\'s call of the engagement update (ENGAGE_CALL) and its '
        'alive ship list loop\'s call of the push (ALIVE_CALL) go through relays that keep every argument register and '
        'the stack, ask for the table slot of the item twice the distance ahead and the lines of the item the distance '
        'ahead (a fleet\'s ship counts, combat state, combat part and reinforcement counts; a ship\'s id and kind), and '
        'jump to the routine. With ship_step_skip, its serve run also asks for the lines of the ships '
        'ahead and of their fleets, from the walk\'s entries. Prefetches change no memory, so the loops run as the '
        'engine\'s. Off by default until its first bench. Proof: tests/micro_prefetch_test.cpp and '
        'tests/hangar_refill_test.cpp (the ship loop), discovery: tools/micro_prefetch.py.')


def write_manifest(binary, manifest_path):
    raw = manifest_path.read_bytes().decode('utf-8')
    manifest = json.loads(raw)
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    found = main_discovery(binary)
    manifest['micro_prefetch'] = found
    note = NOTE
    for key, value in (('ENGAGE_CALL', found['engage_call']), ('ALIVE_CALL', found['alive_call']),
                       ('(MICRO)', f'({found["micro"]["rva"]})')):
        note = note.replace(key, value)
    manifest['features']['micro_prefetch'] = dict(bit=2**62, word=2, state='standalone passed', note=note)
    text = json.dumps(manifest, indent=2) + '\n'
    if '\r\n' in raw:
        text = text.replace('\n', '\r\n')    # a CRLF manifest stays CRLF, so no other line changes
    manifest_path.write_bytes(text.encode('utf-8'))
    print(f'{manifest_path}: micro_prefetch written (micro {found["micro"]["rva"]}, engage call {found["engage_call"]}, '
          f'alive call {found["alive_call"]})')


def fixture(binary, manifest_path, output):
    """micro_prefetch.bin: b'SMTMPF01'; the routine count (1); the micro update's rva, size, bytes, the external count,
    then per external its kind (0 call, 1 jump, 2 rip, 3 gs), offset and target."""
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    stored = manifest['micro_prefetch']
    found = main_discovery(binary)
    for key in REVIEWED_KEYS + ('micro',):
        if stored[key] != found[key]:
            raise SystemExit(f'micro_prefetch.{key}: the reviewed manifest says {stored[key]}, the code {found[key]}')
    data = bytearray(b'SMTMPF01' + struct.pack('<I', 1))
    r = stored['micro']
    rva, size = int(r['rva'], 16), r['size']
    data += struct.pack('<QI', rva, size) + binary.read(rva, size) + struct.pack('<I', len(r['externals']))
    for e in r['externals']:
        data += struct.pack('<IIQ', KIND_CODES[e['kind']], int(e['offset'], 16), int(e['target'], 16))
    output.mkdir(parents=True, exist_ok=True)
    (output / 'micro_prefetch.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='micro_prefetch.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'micro_prefetch_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print('Wrote micro_prefetch.bin; game was not launched')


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
                  micro_prefetch=result)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'micro {result["micro"]["rva"]}, engage call {result["engage_call"]}, alive call {result["alive_call"]}, '
          f'loop bodies {result["loop_instructions"]} instructions; wrote {args.output}')


if __name__ == '__main__':
    main()
