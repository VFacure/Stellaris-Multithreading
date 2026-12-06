"""Discovery report, manifest section and test fixture for feature strike_craft_prefetch. Static only; the game is never
launched.

    python tools/strike_craft_prefetch.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json --output <report.json>
    python tools/strike_craft_prefetch.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json --write
    python tools/strike_craft_prefetch.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json
                                          --output research/private/<id>
    python tools/strike_craft_prefetch.py --exe <stellaris.exe> --manifest <manifest> --dump    (the span's lines)

Ten times a game day the strike craft pass runs every craft's update on every engine thread: each task claims runs of
the pass's craft ids and, per id, looks the craft and its ship up in their tables before calling the craft's update.
The feature redirects the loop's first call per item (the engine's per-item routine) through a relay that keeps every
argument register and the stack, asks for the lines the next items' lookups read, and jumps to the engine's routine
(src/strike_craft_prefetch.hpp).

Rules, checked on the executable:

- The loop's chunk is the one routine that loads the null craft (the strike_craft_speed section's null_craft_global,
  which tools/strike_craft_speed.py proves) and holds the reviewed loop (LOOP_SHAPE over its claim loop, every register,
  offset and constant fixed). Its root is the pass's task body: a `jmp` to it from a thunk `mov rcx, [rcx + 8]` that a
  task's table of functions names. The body, the chunk, the body's epilogue and the thread-safe static's
  initialisation follow each other: the SPAN, checked whole by its hash (SPAN_SHAPE pins its normalized lines).
- The loop reads the craft table and the null craft, the ship table and the null ship that strike_craft_speed's section
  names; REVIEWED_LINES are the instructions the relay and src/strike_craft_prefetch.hpp rely on: the list holder in r12,
  the claim's end in esi, the place in ebx, the ids at [[r12] + 0x10], the two lookups (slots at +0x18, capacity at
  +0x20, the object at +8 of 16-byte slots; the craft's id at +8, its ship id at +0xc0, the ship's id at +0x18), the
  craft's +0x130, the step and the claims.
- In the loop body no instruction writes rbx, rsi or r12 except the step, the body does not move rsp, and every branch
  stays in it, except one to the static's initialisation, which writes none of the three, does not move rsp, and only
  branches back into the loop at the item call's setup; their calls are to routines that keep them (the x64 calling
  convention).
- The redirected site is the loop's first call, a direct `call rel32`.

The fixture strike_craft_prefetch.bin holds the span.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

from capstone import x86

from binary_query import Binary
from combat_map_lean import root_of
from fleet_prefetch import callee_at
from strike_craft_speed import describe, normalized, shape

SPAN_SHAPE = 'ecda55ea603a866dfcbafb59e6273565eb0ad73228ff6fd01f4387291eaee934'   # the body to the initialisation's end
LOOP_SHAPE = '5d4fb1774012300b85deb510534b06cf189ec53e6fd896938d4296add8040f98'   # the chunk's +0x1c..+0x165
CHUNK = 0x34                # the loop's chunk, from the body's entry
ITEM_CALL = CHUNK + 0x72    # the loop's call of the engine's per-item routine
LOOP = (CHUNK + 0x5c, CHUNK + 0x141)          # the loop's body: its head to the instruction after its back edge
STEP = CHUNK + 0x132        # inc ebx
INIT_BRANCH = CHUNK + 0x65  # jg to the static's initialisation
INIT_RETURN = CHUNK + 0x6b  # where it comes back: the item call's setup
GLOBALS = dict(craft_table=CHUNK + 0x77, null_craft=CHUNK + 0xb9, ship_table=CHUNK + 0xc0, null_ship=CHUNK + 0xf9)
REVIEWED_LINES = (
    (CHUNK + 0x1c, 'mov r12, qword ptr [r15 + 0x28]'), (CHUNK + 0x20, 'lea eax, [rbx + r13]'), (CHUNK + 0x24, 'cmp eax, ebp'),
    (CHUNK + 0x26, 'mov esi, ebp'), (CHUNK + 0x28, 'cmovl esi, eax'), (CHUNK + 0x2b, 'cmp ebx, esi'),
    (CHUNK + 0x5c, 'mov eax, dword ptr [r14]'), (CHUNK + 0x7e, 'mov dword ptr [rax + 0x10], ebx'),
    (CHUNK + 0x86, 'mov rax, qword ptr [r12]'), (CHUNK + 0x8a, 'movsxd rdx, ebx'), (CHUNK + 0x8d, 'mov rcx, qword ptr [rax + 0x10]'),
    (CHUNK + 0x91, 'mov r8d, dword ptr [rcx + rdx*4]'), (CHUNK + 0x98, 'and eax, 0xffffff'),
    (CHUNK + 0x9d, 'cmp eax, dword ptr [rdi + 0x20]'), (CHUNK + 0xa2, 'mov rdi, qword ptr [rdi + 0x18]'),
    (CHUNK + 0xa9, 'mov rdi, qword ptr [rdi + rax*8 + 8]'), (CHUNK + 0xb3, 'cmp dword ptr [rdi + 8], r8d'),
    (CHUNK + 0xcc, 'mov r9d, dword ptr [rdi + 0xc0]'), (CHUNK + 0xd6, 'and eax, 0xffffff'),
    (CHUNK + 0xdb, 'cmp eax, dword ptr [rdx + 0x20]'), (CHUNK + 0xe2, 'mov rax, qword ptr [rdx + 0x18]'),
    (CHUNK + 0xe9, 'mov r8, qword ptr [rax + rcx*8 + 8]'), (CHUNK + 0xf3, 'cmp dword ptr [r8 + 0x18], r9d'),
    (CHUNK + 0x100, 'mov rdx, qword ptr [rdi + 0x130]'), (CHUNK + 0x132, 'inc ebx'), (CHUNK + 0x139, 'cmp ebx, esi'),
    (CHUNK + 0x15b, 'mov ebx, r13d'), (CHUNK + 0x15e, 'lock xadd dword ptr [r15], ebx'), (CHUNK + 0x163, 'cmp ebx, ebp'),
    (0x0f, 'mov r13d, dword ptr [rcx + 0x20]'), (0x16, 'mov ebp, dword ptr [rcx + 0x18]'), (0x28, 'lock xadd dword ptr [rcx], ebx'),
)
RBX = {x86.X86_REG_RBX, x86.X86_REG_EBX, x86.X86_REG_BX, x86.X86_REG_BL, x86.X86_REG_BH}
RSI = {x86.X86_REG_RSI, x86.X86_REG_ESI, x86.X86_REG_SI, x86.X86_REG_SIL}
R12 = {x86.X86_REG_R12, x86.X86_REG_R12D, x86.X86_REG_R12W, x86.X86_REG_R12B}


def global_read(binary, begin, offset):
    """The RIP-relative global the instruction at begin + offset reads."""
    ins = next(binary.cs.disasm(binary.read(begin + offset, 16), begin + offset))
    for op in ins.operands:
        if op.type == x86.X86_OP_MEM and op.mem.base == x86.X86_REG_RIP:
            return ins.address + ins.size + op.mem.disp
    raise SystemExit(f'body+{offset:#x}: `{ins.mnemonic} {ins.op_str}` reads no global')


def prove(begin, ins, init):
    """The loop body and the initialisation it may branch to write none of rbx, rsi, r12 (but the step), move no rsp, and
    branch only inside the loop, to the initialisation's start, or from it back to INIT_RETURN."""
    checked = 0
    for i in ins:
        offset = i.address - begin
        in_loop = LOOP[0] <= offset < LOOP[1]
        in_init = init[0] <= offset < init[1]
        if not (in_loop or in_init):
            continue
        checked += 1
        _, written = i.regs_access()
        for reg in written:
            if reg in RBX and offset == STEP:
                continue
            if reg in RBX | RSI | R12:
                raise SystemExit(f'body+{offset:#x}: `{i.mnemonic} {i.op_str}` writes a register the relay reads')
        if i.mnemonic in ('push', 'pop') or (i.mnemonic != 'call' and x86.X86_REG_RSP in written):
            raise SystemExit(f'body+{offset:#x}: moves rsp')
        if i.mnemonic.startswith('j'):
            if i.operands[0].type != x86.X86_OP_IMM:
                raise SystemExit(f'body+{offset:#x}: an indirect jump')
            goal = i.operands[0].imm - begin
            fine = (LOOP[0] <= goal <= LOOP[1]) if in_loop else (init[0] <= goal < init[1] or goal == INIT_RETURN)
            if in_loop and offset == INIT_BRANCH and goal == init[0]:
                fine = True
            if not fine:
                raise SystemExit(f'body+{offset:#x}: a branch to +{goal:#x} leaves the reviewed paths')
        if in_init and i.mnemonic == 'ret':
            raise SystemExit(f'body+{offset:#x}: the initialisation returns instead of going back to the loop')
    return checked


def find_chunk(binary, manifest):
    s = manifest['strike_craft_speed']
    null_craft = int(s['null_craft_global'], 16)
    found = []
    seen = set()
    for ref in binary.address_refs(null_craft):
        span = binary.enclosing(int(ref['rva'], 16))
        if not span or span in seen:
            continue
        seen.add(span)
        lines, _, _ = normalized(binary, span[0], span[1])
        if shape({o: t for o, t in lines.items() if 0x1c <= o <= 0x165}) == LOOP_SHAPE:
            found.append(span)
    if len(found) != 1:
        raise SystemExit(f'strike craft loop: {len(found)} routines load the null craft with the reviewed loop (expected 1)')
    return found[0]


def main_discovery(binary, manifest, dump=False):
    chunk = find_chunk(binary, manifest)
    body = root_of(binary)(chunk[0])
    if body is None or chunk[0] - body != CHUNK:
        raise SystemExit(f'strike craft loop {chunk[0]:#x}: its root is not the reviewed body {CHUNK:#x} before it')
    epilogue = binary.enclosing(chunk[1])
    init = binary.enclosing(epilogue[1]) if epilogue else None
    if not epilogue or epilogue[0] != chunk[1] or not init or init[0] != epilogue[1]:
        raise SystemExit('strike craft body: the epilogue and the initialisation do not follow the loop')
    end = init[1]
    lines, names, ins = normalized(binary, body, end)
    if dump:
        for o in sorted(lines):
            print(f'{o:#06x}: {lines[o]}')
        print('shape', shape(lines))
    if SPAN_SHAPE is not None and shape(lines) != SPAN_SHAPE:
        raise SystemExit(f'strike craft body: the span does not have the reviewed shape ({shape(lines)})')
    for offset, expected in REVIEWED_LINES:
        if lines.get(offset) != expected:
            raise SystemExit(f'body+{offset:#x}: reviewed `{expected}`, found `{lines.get(offset)}`')
    s = manifest['strike_craft_speed']
    for key, offset in GLOBALS.items():
        if global_read(binary, body, offset) != int(s[f'{key}_global'], 16):
            raise SystemExit(f'body+{offset:#x}: does not read strike_craft_speed.{key}_global')
    # The task's thunk: `mov rcx, [rcx + 8] ; jmp body`, named by a table of functions.
    thunks = [int(r['rva'], 16) - 4 for r in binary.address_refs(body) if r['kind'] == 'branch_candidate']
    thunks = [t for t in thunks if binary.read(t, 9) == b'\x48\x8b\x49\x08\xe9' + struct.pack('<i', body - (t + 9))]
    image_base = binary.pe.OPTIONAL_HEADER.ImageBase
    named = [t for t in thunks if binary.data.find(struct.pack('<Q', image_base + t)) != -1]
    if len(named) != 1:
        raise SystemExit(f'strike craft body {body:#x}: {len(named)} task thunks reach it (expected 1)')
    target = callee_at(lines, names, ITEM_CALL, 'body')
    if lines[INIT_BRANCH].split()[0] != 'jg' or init[0] - body != lines_branch_goal(ins, body, INIT_BRANCH):
        raise SystemExit('strike craft loop: its one branch out does not go to the initialisation')
    checked = prove(body, ins, (init[0] - body, end - body))
    return dict(span=describe(binary, body, end - body), shape=dict(item_loop=LOOP_SHAPE), item_call=hex(body + ITEM_CALL),
                item_target=hex(target), craft_table_global=s['craft_table_global'], ship_table_global=s['ship_table_global'],
                thunk=hex(named[0]), loop_instructions=checked)


def lines_branch_goal(ins, begin, offset):
    for i in ins:
        if i.address - begin == offset:
            return i.operands[0].imm - begin
    raise SystemExit(f'body+{offset:#x}: no instruction')


KIND_CODES = dict(call=0, jump=1, rip=2, gs=3)
REVIEWED_KEYS = ('shape', 'item_call', 'item_target', 'craft_table_global', 'ship_table_global', 'thunk')
NOTE = ('Second mask word, bit 38. Ten times a game day the strike craft pass runs every craft\'s update on every engine '
        'thread; its per-item loop (in the task body BODY) looks each craft and its ship up in their tables, and those '
        'lookups wait on memory. The loop\'s first call per item (ITEM_CALL) goes through a relay that keeps every argument '
        'register and the stack, asks for the next items\' table slots and the craft and ship lines one to four items '
        'ahead inside the thread\'s claim (each stage resolving through the tables as the loop does), and jumps to the '
        'engine\'s routine. Prefetches change no memory, so the pass runs as the engine\'s. Off by default until its first '
        'bench. Proof: tests/strike_craft_prefetch_test.cpp, discovery: tools/strike_craft_prefetch.py.')


def write_manifest(binary, manifest_path):
    raw = manifest_path.read_bytes().decode('utf-8')
    manifest = json.loads(raw)
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    found = main_discovery(binary, manifest)
    manifest['strike_craft_prefetch'] = found
    note = NOTE.replace('ITEM_CALL', found['item_call']).replace('BODY', found['span']['rva'])
    manifest['features']['strike_craft_prefetch'] = dict(bit=2**38, word=2, state='standalone passed', note=note)
    text = json.dumps(manifest, indent=2) + '\n'
    if '\r\n' in raw:
        text = text.replace('\n', '\r\n')
    manifest_path.write_bytes(text.encode('utf-8'))
    print(f'{manifest_path}: strike_craft_prefetch written (body {found["span"]["rva"]}, item call {found["item_call"]})')


def fixture(binary, manifest_path, output):
    """strike_craft_prefetch.bin: b'SMTSCP01'; the routine count (1); the span's rva, size, bytes, the external count,
    then per external its kind (0 call, 1 jump, 2 rip, 3 gs), offset and target."""
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    stored = manifest['strike_craft_prefetch']
    found = main_discovery(binary, manifest)
    for key in REVIEWED_KEYS + ('span',):
        if stored[key] != found[key]:
            raise SystemExit(f'strike_craft_prefetch.{key}: the reviewed manifest says {stored[key]}, the code {found[key]}')
    data = bytearray(b'SMTSCP01' + struct.pack('<I', 1))
    r = stored['span']
    rva, size = int(r['rva'], 16), r['size']
    data += struct.pack('<QI', rva, size) + binary.read(rva, size) + struct.pack('<I', len(r['externals']))
    for e in r['externals']:
        data += struct.pack('<IIQ', KIND_CODES[e['kind']], int(e['offset'], 16), int(e['target'], 16))
    output.mkdir(parents=True, exist_ok=True)
    (output / 'strike_craft_prefetch.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='strike_craft_prefetch.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'strike_craft_prefetch_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8',
                                                              newline='\n')
    print('Wrote strike_craft_prefetch.bin; game was not launched')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', required=True)
    parser.add_argument('--fixture', type=Path)
    parser.add_argument('--manifest', type=Path, help='the reviewed manifest (its strike_craft_speed section names the tables)')
    parser.add_argument('--write', action='store_true')
    parser.add_argument('--dump', action='store_true')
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
    result = main_discovery(binary, json.loads(args.manifest.read_text(encoding='utf-8')), dump=args.dump)
    if args.dump:
        return
    if not args.output:
        parser.error('--output is required for a discovery report')
    report = dict(executable_sha256=binary.sha256, game_launched=False, status='discovery report, not a manifest',
                  strike_craft_prefetch=result)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'body {result["span"]["rva"]}, item call {result["item_call"]} -> {result["item_target"]}, loop '
          f'{result["loop_instructions"]} instructions; wrote {args.output}')


if __name__ == '__main__':
    main()
