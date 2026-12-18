"""The engine's job system: its start-up spawn, its worker pool, and the routine that resizes a priority group, proven
from the instructions for the feature engine_task_threads (second mask word). Static only; the game is never launched.

    python tools/engine_task_threads.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json
    python tools/engine_task_threads.py ... --write                    writes the manifest section
    python tools/engine_task_threads.py ... --fixture research/private/<id>   writes engine_task_threads.bin

What the engine does (4.6.1):

- The spawn routine is the one routine that names "Spawning %d worker threads". The game's start-up calls it once, on
  the main thread, with the `threads=` launch option (-1 when absent). It asks the machine's core count (the larger of
  the physical cores and half the hardware threads, at least 4), takes that count less one by default (an explicit
  count is clamped to at most the core count), builds the pool with its three priority groups (above normal, normal,
  below normal), adds the workers, and hands the pool to the publish routine, which stores it in the pool global.
- The resize routine sets one group's worker count: (pool, count, group), group 2 above normal, 1 normal, 0 below
  normal. Growing tail-calls the routine that adds workers; the add routine creates each worker in the group's next slot.
  The engine's own console command `Threading.TaskThreadCount` calls it with the pool global, for the normal group
  and then the below normal group. Nothing clamps the count there. In 4.6.2 the compiler inlined the normal group's
  call: the command reads the normal count from the pool and calls the add routine (or the shrink) with group 1
  itself, and calls the resize routine for the below normal group only. The resize routine is the same code.
- The engine's parallel passes size their tasks from the normal group's count: the templated parallel-for and the
  AI dispatcher read the pool global, then the normal group's count, add one for the calling thread, and make that
  many tasks at most. The count lies right after the group's 64 worker slots.
"""
import argparse
import hashlib
import json
import re
import struct
from pathlib import Path

from binary_query import Binary
from code_patches import find_all, routine_of, text_section
from extract_test_kernels import externals

SECTION = 'engine_task_threads'
NOTE = ('Feature engine_task_threads. Checked by tools/engine_task_threads.py; see research/Offload Framework.md, '
        'The tick\'s own day, decoded.')
NORMAL = 1  # the normal priority group's code in the resize routine's third argument


def routine_record(binary, rva):
    start, size = routine_of(binary, rva, trim_tables=True)
    if start != rva:
        raise SystemExit(f'{rva:#x}: not a routine start')
    code = binary.read(start, size)
    return dict(rva=hex(start), size=size, sha256=hashlib.sha256(code).hexdigest(),
                externals=[dict(kind=k, offset=hex(o), target=hex(t)) for k, o, t in externals(binary, code, start)])


def rel32(binary, at):
    return at + 4 + struct.unpack('<i', binary.read(at, 4))[0]


def string_rvas(binary, text):
    raw, found = text.encode() + b'\0', set()
    for section in binary.pe.sections:
        data = binary.data[section.PointerToRawData:section.PointerToRawData + section.SizeOfRawData]
        i = data.find(raw)
        while i >= 0:
            found.add(section.VirtualAddress + i)
            i = data.find(raw, i + 1)
    if not found:
        raise SystemExit(f'string not found: {text!r}')
    return found


def lea_users(binary, text_rva, text, targets):
    """Routines holding a decoded `lea r64, [rip + x]` of one of `targets`."""
    users = set()
    for opcode in (b'\x48\x8d', b'\x4c\x8d'):
        for h in find_all(text_rva, text, opcode + b'\0' * 5, [True, True] + [False] * 5):
            if binary.read(h + 2, 1)[0] & 0xc7 != 0x05 or rel32(binary, h + 3) not in targets:
                continue
            span = binary.enclosing(h)
            if not span:
                continue
            starts = {i.address for i in binary.cs.disasm(binary.read(span[0], span[1] - span[0]), span[0])}
            if h in starts:
                users.add(span[0])
    return users


def instructions(binary, rva):
    start, size = routine_of(binary, rva)
    return list(binary.cs.disasm(binary.read(start, size), start))


def text_of(ins):
    return f'{ins.mnemonic} {ins.op_str}'.strip()


def rip_target(ins):
    for op in ins.operands:
        if op.type == 3 and op.mem.base == 41:  # X86_OP_MEM, X86_REG_RIP
            return ins.address + ins.size + op.mem.disp
    return None


def direct_branches(binary, text_rva, text, target):
    calls, jumps = [], []
    for opcode, out in ((b'\xe8', calls), (b'\xe9', jumps)):
        for h in find_all(text_rva, text, opcode + b'\0' * 4, [True, False, False, False, False]):
            if rel32(binary, h + 1) != target:
                continue
            span = binary.enclosing(h)
            if span and h in {i.address for i in binary.cs.disasm(binary.read(span[0], span[1] - span[0]), span[0])}:
                out.append(h)
    return calls, jumps


def pointers_to(binary, target):
    needle = struct.pack('<Q', binary.pe.OPTIONAL_HEADER.ImageBase + target)
    found = []
    for section in binary.pe.sections:
        data = section.get_data()
        i = data.find(needle)
        while i >= 0:
            found.append(section.VirtualAddress + i)
            i = data.find(needle, i + 1)
    return found


def one(found, what):
    if len(found) != 1:
        raise SystemExit(f'{what}: {len(found)} matches (expected 1)')
    return next(iter(found))


def discover(binary, manifest):
    text_rva, text = text_section(binary)
    num = lambda v: int(v, 0)
    # The spawn routine and the console command, from their strings.
    spawn = one(lea_users(binary, text_rva, text, string_rvas(binary, 'Spawning %d worker threads')), 'spawn routine')
    console = one(lea_users(binary, text_rva, text, string_rvas(binary, 'Use Threading.TaskThreadCount [count].')),
                  'console command')
    # The spawn routine has one direct call, from the start-up, and nothing else reaches it.
    calls, jumps = direct_branches(binary, text_rva, text, spawn)
    if len(calls) != 1 or jumps or pointers_to(binary, spawn):
        raise SystemExit(f'spawn routine: {len(calls)} calls, {len(jumps)} jumps, {len(pointers_to(binary, spawn))} '
                         'pointers (expected one call and nothing else)')
    startup_site = calls[0]
    # The console command: `mov r8d, 1; mov edx, <reg>; mov rcx, [rip + pool]; call resize`, then the same with
    # `xor r8d, r8d` for the below-normal group. The pool global and the resize routine come from the first.
    ops = instructions(binary, console)
    pool = resize = None
    for i in range(len(ops) - 3):
        a, b, c, d = ops[i:i + 4]
        if (text_of(a) == f'mov r8d, {NORMAL}' and re.fullmatch(r'mov edx, r\d+d|mov edx, e[a-z]x', text_of(b)) and
                re.fullmatch(r'mov rcx, qword ptr \[rip \+ 0x[0-9a-f]+\]', text_of(c)) and d.mnemonic == 'call' and
                d.operands[0].type == 2):
            pool, resize = rip_target(c), d.operands[0].imm
            break
    inlined = False
    if pool is None:
        # 4.6.2: the normal group's resize is inlined into the command (checked below, once the add routine and the
        # normal count are known); the pool global and the resize routine come from the below-normal call.
        calls = [(rip_target(ops[i + 2]), ops[i + 3].operands[0].imm) for i in range(len(ops) - 3)
                 if text_of(ops[i]) == 'xor r8d, r8d' and re.fullmatch(r'mov edx, r\d+d|mov edx, e[a-z]x', text_of(ops[i + 1]))
                 and re.fullmatch(r'mov rcx, qword ptr \[rip \+ 0x[0-9a-f]+\]', text_of(ops[i + 2]))
                 and ops[i + 3].mnemonic == 'call' and ops[i + 3].operands[0].type == 2]
        if len(calls) != 1:
            raise SystemExit('console command: no call of the resize routine for the normal group')
        (pool, resize), inlined = calls[0], True
    below = [i for i in range(len(ops) - 3) if text_of(ops[i]) == 'xor r8d, r8d' and
             re.fullmatch(r'mov edx, e[a-z]x|mov edx, r\d+d', text_of(ops[i + 1])) and rip_target(ops[i + 2]) == pool and
             ops[i + 3].mnemonic == 'call' and ops[i + 3].operands[0].type == 2 and ops[i + 3].operands[0].imm == resize]
    if len(below) != 1:
        raise SystemExit('console command: the below-normal resize of the same pool is not there once')
    # The publish routine: the spawn routine's call whose callee stores rdx's value (through rbx) into the pool global.
    spawn_ops = instructions(binary, spawn)
    publishers = []
    for ins in spawn_ops:
        if ins.mnemonic != 'call' or ins.operands[0].type != 2:
            continue
        target = ins.operands[0].imm
        span = binary.enclosing(target)
        if not span or span[0] != target:
            continue
        body = instructions(binary, target)
        stores = [x for x in body if x.mnemonic == 'mov' and rip_target(x) == pool and x.operands[0].type == 3]
        if stores:
            publishers.append((ins.address, target, body, stores))
    if len(publishers) != 1:
        raise SystemExit(f'spawn routine: {len(publishers)} callees store the pool global (expected 1)')
    publish_site, publish, publish_ops, stores = publishers[0]
    if len(stores) != 1 or text_of(stores[0]) not in ('mov qword ptr [rip + %#x], rbx' % (stores[0].operands[0].mem.disp),):
        raise SystemExit('publish routine: not one store of rbx into the pool global')
    if not any(text_of(x) == 'mov rbx, rdx' for x in publish_ops[:8]):
        raise SystemExit('publish routine: the stored value is not its second argument')
    # The spawn routine returns true after publishing: `mov al, 1` follows the publish call, then its epilogue.
    after = next(binary.cs.disasm(binary.read(publish_site + 5, 8), publish_site + 5))
    if text_of(after) != 'mov al, 1':
        raise SystemExit('spawn routine: the publish call is not followed by `mov al, 1`')
    # The resize routine picks the group's count field from r8d: 2 above normal, 1 normal, 0 below normal. Its normal
    # field is what `mov eax, <const>` sets on the path where r8d is 1.
    rops = instructions(binary, resize)
    texts = [text_of(x) for x in rops]
    if texts[:2] != ['sub rsp, 0x28', 'mov r10d, edx'] or 'cmp r8d, 2' not in texts or 'cmp r8d, 1' not in texts:
        raise SystemExit('resize routine: not the reviewed group switch')
    consts = [int(m.group(1), 16) for t in texts for m in [re.fullmatch(r'mov (?:eax|ecx), (0x[0-9a-f]+)', t)] if m]
    if len(consts) != 3:
        raise SystemExit(f'resize routine: {len(consts)} group constants (expected 3)')
    above_count, normal_count, below_count = consts
    if not above_count < normal_count < below_count:
        raise SystemExit('resize routine: group constants out of order')
    i = texts.index('cmp r8d, 1')
    if texts[i - 1] != f'mov eax, {normal_count:#x}':
        raise SystemExit('resize routine: the normal group constant does not precede `cmp r8d, 1`')
    if 'mov ecx, dword ptr [rax + r11]' not in texts:
        raise SystemExit('resize routine: the count is not read from pool + group constant')
    # Growing: `jle` past a tail jump to the add routine, with edx the number to add.
    tails = [x for x in rops if x.mnemonic == 'jmp' and x.operands[0].type == 2]
    adds = {x.operands[0].imm for x in tails if binary.enclosing(x.operands[0].imm) and
            binary.enclosing(x.operands[0].imm)[0] == x.operands[0].imm}
    if len(adds) != 2:
        raise SystemExit(f'resize routine: {len(adds)} tail calls (expected 2: grow and shrink)')
    # Which of the two is the add: it is the one the spawn routine also calls (to add its workers).
    spawn_calls = {x.operands[0].imm for x in spawn_ops if x.mnemonic == 'call' and x.operands[0].type == 2}
    add = one(adds & spawn_calls, 'add routine (a resize tail call the spawn routine also calls)')
    shrink = one(adds - {add}, 'shrink routine')
    if inlined:
        # The command loads the same pool global, reads its normal count (the resize routine's group-1 constant) and,
        # when the new count is larger, calls the add routine with the difference and group 1, as the resize would.
        loads = [i for i in range(len(ops) - 1) if re.fullmatch(r'mov rcx, qword ptr \[rip \+ 0x[0-9a-f]+\]', text_of(ops[i]))
                 and rip_target(ops[i]) == pool and
                 re.fullmatch(rf'mov r\d+d, dword ptr \[rcx \+ {normal_count:#x}\]', text_of(ops[i + 1]))]
        grows = [i for i in range(2, len(ops)) if ops[i].mnemonic == 'call' and ops[i].operands[0].type == 2 and
                 ops[i].operands[0].imm == add and text_of(ops[i - 2]) == f'mov r8d, {NORMAL}']
        shrinks = [i for i in range(1, len(ops)) if ops[i].mnemonic == 'call' and ops[i].operands[0].type == 2 and
                   ops[i].operands[0].imm == shrink and text_of(ops[i - 1]) == f'mov r8d, {NORMAL}']
        if len(loads) != 1 or len(grows) != 1 or len(shrinks) != 1 or not loads[0] < grows[0]:
            raise SystemExit('console command: the inlined normal-group resize is not the reviewed one '
                             f'({len(loads)} count reads, {len(grows)} adds, {len(shrinks)} shrinks with group 1)')
    # The add routine creates each worker in the group's next slot: its create callee sets, for the normal group,
    # the slots base and reads the count; the slots run from there to the count, 8 bytes each.
    aops = instructions(binary, add)
    creators = {x.operands[0].imm for x in aops if x.mnemonic == 'call' and x.operands[0].type == 2}
    slots = None
    for c in sorted(creators):
        span = binary.enclosing(c)
        if not span or span[0] != c:
            continue
        cops = [text_of(x) for x in instructions(binary, c)[:40]]
        if 'cmp r8d, 2' not in cops or f'mov eax, {normal_count:#x}' not in cops:
            continue
        j = cops.index(f'mov eax, {normal_count:#x}')
        window = cops[j - 3:j + 2]
        bases = [int(m.group(1), 16) for t in window for m in [re.fullmatch(r'mov ebp, (0x[0-9a-f]+)', t)] if m]
        if len(bases) == 1:
            slots = (c, bases[0])
            break
    if slots is None:
        raise SystemExit('add routine: no creator with the normal group slot base')
    create, slots_offset = slots
    if not 0 < normal_count - slots_offset <= 0x400 or (normal_count - slots_offset) % 8:
        raise SystemExit('create routine: the slots do not end at the count')
    capacity = (normal_count - slots_offset) // 8
    # The passes read the normal count: routines that load the pool global, then read a dword at the normal
    # constant from that register within the next three instructions.
    readers = set()
    for opcode in (b'\x48\x8b', b'\x4c\x8b'):
        for h in find_all(text_rva, text, opcode + b'\0' * 5, [True, True] + [False] * 5):
            if binary.read(h + 2, 1)[0] & 0xc7 != 0x05 or rel32(binary, h + 3) != pool:
                continue
            seq = list(binary.cs.disasm(binary.read(h, 40), h))
            if not seq or seq[0].address != h or seq[0].size != 7:
                continue
            reg = seq[0].op_str.split(',')[0]
            for ins in seq[1:4]:
                if re.fullmatch(rf'mov e[a-z]x, dword ptr \[{reg} \+ {normal_count:#x}\]', text_of(ins)):
                    span = binary.enclosing(h)
                    if span:
                        readers.add(span[0])
                    break
    if len(readers) < 8:
        raise SystemExit(f'passes: only {len(readers)} routines read the normal count after loading the pool')
    # The templated parallel-for reads it, adds one and takes the smaller with its own task limit.
    template = 0
    for r in readers:
        rtexts = [text_of(x) for x in instructions(binary, r)[:40]]
        for k in range(len(rtexts) - 1):
            if rtexts[k] == f'mov eax, dword ptr [rax + {normal_count:#x}]' and rtexts[k + 1] in ('inc eax', 'nop'):
                template += 1
                break
    if template < 4:
        raise SystemExit(f'passes: {template} templated parallel-for instances add one to the normal count (expected 4+)')
    return dict(spawn=routine_record(binary, spawn), publish=routine_record(binary, publish),
                resize=routine_record(binary, resize), add=hex(add), shrink=hex(shrink), create=hex(create),
                console=hex(console), startup_site=hex(startup_site), publish_site=hex(publish_site),
                pool_global=hex(pool), normal_group=NORMAL, count_offset=hex(normal_count),
                above_count_offset=hex(above_count), below_count_offset=hex(below_count),
                slots_offset=hex(slots_offset), capacity=capacity, readers=len(readers), template_readers=template)


def strip_notes(value):
    if isinstance(value, dict):
        return {k: strip_notes(v) for k, v in value.items() if k != 'note'}
    if isinstance(value, list):
        return [strip_notes(v) for v in value]
    return value


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--exe', required=True)
    parser.add_argument('--manifest', required=True, type=Path)
    parser.add_argument('--write', action='store_true', help='write the manifest section')
    parser.add_argument('--fixture', type=Path, help='write engine_task_threads.bin into this folder')
    args = parser.parse_args()
    manifest = json.loads(args.manifest.read_text(encoding='utf-8'))
    try:
        binary = Binary(args.exe, expected_sha256=manifest['executable']['sha256'])
    except ValueError as error:
        raise SystemExit(str(error))
    found = discover(binary, manifest)
    if args.write:
        manifest[SECTION] = dict(note=NOTE, **found)
        ending = '\r\n' if b'\r\n' in args.manifest.read_bytes()[:4096] else '\n'
        args.manifest.write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8', newline=ending)
        print(f'{SECTION}: wrote the section into {args.manifest}')
    elif strip_notes(manifest.get(SECTION)) != found:
        raise SystemExit(f'{SECTION}: the manifest differs from the instructions')
    if args.fixture:
        # engine_task_threads.bin: b'SMTETT01'; the routine count; per routine (spawn, publish, resize): rva, size,
        # bytes, the external count, then per external its kind (0 call, 1 jump, 2 rip, 3 gs), offset and target. The
        # test runs these bytes at their RVAs with a stand-in at every call and jump target.
        kinds = dict(call=0, jump=1, rip=2, gs=3)
        data = bytearray(b'SMTETT01')
        blocks = [found['spawn'], found['publish'], found['resize']]
        data += struct.pack('<I', len(blocks))
        for b in blocks:
            rva, size = int(b['rva'], 16), b['size']
            data += struct.pack('<QI', rva, size) + binary.read(rva, size) + struct.pack('<I', len(b['externals']))
            for e in b['externals']:
                data += struct.pack('<IIQ', kinds[e['kind']], int(e['offset'], 16), int(e['target'], 16))
        args.fixture.mkdir(parents=True, exist_ok=True)
        (args.fixture / 'engine_task_threads.bin').write_bytes(bytes(data))
        (args.fixture / 'engine_task_threads_fixture.json').write_text(json.dumps(
            dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                 fixture='engine_task_threads.bin', sha256=hashlib.sha256(data).hexdigest(), routines=len(blocks)),
            indent=2) + '\n', encoding='utf-8', newline='\n')
        print(f'Wrote engine_task_threads.bin with {len(blocks)} routines; game was not launched')
    print(f'{SECTION}: spawn {found["spawn"]["rva"]} (one call at {found["startup_site"]}), pool {found["pool_global"]}, '
          f'resize {found["resize"]["rva"]} (add {found["add"]}, shrink {found["shrink"]}), normal count '
          f'+{found["count_offset"]} after {found["capacity"]} slots at +{found["slots_offset"]}; '
          f'{found["readers"]} routines read it ({found["template_readers"]} templated parallel-fors)')


if __name__ == '__main__':
    main()
