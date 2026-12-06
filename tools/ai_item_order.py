"""The AI dispatcher and everything it hands its list of country AIs to, proven from the instructions for the feature
ai_item_order (second mask word). Static only; the game is never launched.

    python tools/ai_item_order.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json
    python tools/ai_item_order.py ... --write                    writes the manifest section
    python tools/ai_item_order.py ... --fixture research/private/<id>   writes ai_item_order.bin

What the engine does (4.6.1; research/Offload Framework.md, The AI dispatcher's long item):

- The AI phase (the phase map's tick/ai routine, 4.6.1 0x300820) calls the dispatcher once a tick with its list of
  country AIs: `mov rcx, [r13 + 0x90]` (the pointers) and `mov edx, [r13 + 0x9c]` (their count). After the call it walks
  the same list itself, in its own order, to hand each AI's queued commands to the session.
- The dispatcher (4.6.1 0xc93650, 4.6.0 0xc91d10) keeps the pointer in one stack slot (`[rbp + 0x40]`) and reads the
  list only through that slot: a serial loop (`data[i]`, then the item's slot +0x40) when the task threads are off; the
  engine's parallel-for (mode 3) when the AI debug flag is on or the ticks per turn are not 1; and otherwise, the
  defaults, the frame-smoothing runner with the slot's address and a descriptor of [0, count) in mode 3, grain 1.
- The runner (4.6.1 0xc93990, 4.6.0 0xc92050) keeps that address in r14 and reads the list only as `[r14]` (its own
  serial loop on a one-core machine, the same `data[i]` and slot +0x40) and by storing r14 into its functor at +0x28,
  which it hands to its task builder. The builder's two job templates store one job vtable; the job's run slot (+0x10)
  is a thunk `mov rcx, [rcx + 8]; jmp body`.
- The body (4.6.1 0xc953c0) claims `grain` items at a time from the functor's counter (`lock xadd [functor]`) until the
  end (+0x18); for each claimed index it writes the index into the thread's index record, then calls slot +0x40 of
  `[[functor + 0x28]][i]`. Nothing else reads the list.
- The index record (+0x10 of the object the getter returns) is written before each item call by 229 sites and read by
  one routine only, which prints it as `[i%u]` into the engine's log line prefix.

So a dispatcher handed a different array of the same pointers runs every item of the list exactly once, on the same
object, and only the claim order changes. The DLL hands it such a copy, and only on the frame-smoothing path.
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
from pass_grain import instructions, normalised, routine_record, text_of

SECTION = 'ai_item_order'
NOTE = ('Feature ai_item_order. Checked by tools/ai_item_order.py; see research/Offload Framework.md, The AI '
        'dispatcher\'s long item.')
# SHA-256 of the normalised instructions (RIP displacements as X, inner branches as offsets, outer calls named
# EXTERNAL), the same on 4.6.0 and 4.6.1.
DISPATCHER_SHAPE = '238cac0d56589ece27ad922b851484e2cc74dcdfd706ebdfa09c94c4147bdb98'
RUNNER_SHAPE = '6387972865ff5a0fe1336a247c1a26c3da5aaa05838a5614745b2f1e0961f4fe'
BODY_SHAPE = '55544184c7dcff9be700577e0302f18052eed31d5f824822f02eb162554fe38d'
LIST, COUNT = 0x90, 0x9c        # the AI phase's list: its pointers and their count
SLOT = '[rbp + 0x40]'           # the dispatcher's one slot for the list's pointer
ITEM_CALL = ['mov rcx, qword ptr [rax + rcx*8]', 'mov rax, qword ptr [rcx]', 'call qword ptr [rax + 0x40]']


def shape_hash(binary, rva):
    return hashlib.sha256('\n'.join(normalised(binary, rva, {})).encode()).hexdigest()


def one(found, what):
    if len(found) != 1:
        raise SystemExit(f'{what}: {len(found)} matches (expected 1)')
    return next(iter(found))


def follows(texts, k, expected):
    return texts[k + 1:k + 1 + len(expected)] == expected


def rip_target(ins):
    for op in ins.operands:
        if op.type == 3 and op.mem.base == 41:  # x86 rip
            return ins.address + ins.size + op.mem.disp
    return None


def plain(ops):
    return [re.sub(r'rip \+ 0x[0-9a-f]+', 'rip + X', text_of(i)) for i in ops]


def call_target(ins):
    return ins.operands[0].imm if ins.mnemonic == 'call' and ins.operands[0].type == 2 else None


def dispatcher_facts(binary, rva):
    ops = instructions(binary, rva)
    texts = plain(ops)
    if texts[:9] != ['mov qword ptr [rsp + 0x10], rbx', 'push rbp', 'push rsi', 'push rdi', 'push r14', 'push r15',
                     'mov rbp, rsp', 'sub rsp, 0x70', 'mov r14d, edx'] or texts[9] != 'mov rdi, rcx':
        raise SystemExit(f'dispatcher {rva:#x}: not the reviewed prologue (count in r14d, list in rdi)')
    # After `mov rdi, rcx`, rdi's next use is the store into the slot, and the one after that overwrites it.
    mentions = [t for t in texts[10:] if re.search(r'\b(rdi|edi|dil)\b', t)]
    if (len(mentions) < 2 or mentions[0] != 'mov qword ptr [rbp + 0x40], rdi' or
            not re.match(r'(movzx edi|mov edi|mov rdi), ', mentions[1]) or 'rdi' in mentions[1].split(', ', 1)[1]):
        raise SystemExit(f'dispatcher {rva:#x}: the list pointer is used other than through its slot')
    uses = [(k, t) for k, t in enumerate(texts) if SLOT in t]
    kinds = []
    for k, t in uses:
        if t == 'mov qword ptr [rbp + 0x40], rdi':
            kinds.append('store')
        elif t == 'lea rcx, [rbp + 0x40]' and ops[k + 1].mnemonic == 'call' and texts[k - 3:k] == [
                'mov r9d, 3', 'mov r8d, r14d', 'xor edx, edx']:
            kinds.append('parallel_for')
        elif t == 'mov rax, qword ptr [rbp + 0x40]' and follows(texts, k, ITEM_CALL):
            kinds.append('serial')
        elif t == 'lea rdx, [rbp + 0x40]' and texts[k + 1] == 'lea rcx, [rbp - 0x20]' and ops[k + 2].mnemonic == 'call':
            kinds.append('runner')
        else:
            raise SystemExit(f'dispatcher {rva:#x}: an unreviewed use of the list slot: {t}')
    if sorted(kinds) != ['parallel_for', 'parallel_for', 'runner', 'serial', 'store']:
        raise SystemExit(f'dispatcher {rva:#x}: the list slot\'s uses are {sorted(kinds)}')
    runner = call_target(ops[next(k for k, t in uses if t == 'lea rdx, [rbp + 0x40]') + 2])
    # The descriptor the runner gets: [rbp - 0x20] pool, -0x18 group 1 and begin 0, -0x10 end (the count), -0xc the
    # threads, -8 the grain 1, -4 mode 3.
    for line in ('mov qword ptr [rbp - 0x18], 1', 'mov dword ptr [rbp - 0x10], r14d', 'mov dword ptr [rbp - 8], 1',
                 'mov dword ptr [rbp - 4], 3'):
        if texts.count(line) != 1:
            raise SystemExit(f'dispatcher {rva:#x}: descriptor line missing: {line}')
    # The switches, in the order the dispatcher reads them.
    debug = rip_target(ops[next(k for k, t in enumerate(texts) if t == 'cmp byte ptr [rip + X], 0')])
    k_threads = next(k for k, t in enumerate(texts) if t == 'cmp byte ptr [rip + X], 0' and texts[k + 1] == 'sete dl')
    threads = rip_target(ops[k_threads])
    k_ticks = next(k for k, t in enumerate(texts) if t == 'mov ecx, dword ptr [rip + X]')
    ticks = rip_target(ops[k_ticks])
    if not any(t == 'cmp ecx, 1' and texts[k + 1].startswith('je ') for k, t in enumerate(texts)):
        raise SystemExit(f'dispatcher {rva:#x}: no `cmp ecx, 1; je` to the runner')
    if debug == threads or None in (debug, threads, ticks):
        raise SystemExit(f'dispatcher {rva:#x}: the switches are not three distinct globals')
    return runner, dict(debug_flag=hex(debug), task_threads_flag=hex(threads), ticks_per_turn=hex(ticks))


def runner_facts(binary, rva):
    ops = instructions(binary, rva)
    texts = plain(ops)
    k = texts.index('mov r14, rdx')
    later = [(j, t) for j, t in enumerate(texts) if j > k and re.search(r'\br14\b', t)]
    # r14 is the list slot's address until it is stored into the functor and reloaded with the job vtable's address.
    first = [t for _, t in later[:4]]
    if first != ['mov rax, qword ptr [r14]', 'mov qword ptr [rbp - 0x68], r14', 'lea r14, [rip + X]',
                 'mov qword ptr [rbp + 0xd0], r14']:
        raise SystemExit(f'runner {rva:#x}: r14 is used other than as the reviewed list slot: {first}')
    j = later[0][0]
    if not follows(texts, j, ITEM_CALL):
        raise SystemExit(f'runner {rva:#x}: its serial loop does not call slot +0x40 of data[i]')
    calls = [i for i in ops if i.mnemonic == 'call']
    builder_at = next(n for n, t in enumerate(texts) if t == 'mov rcx, qword ptr [rdi]' and ops[n + 1].mnemonic == 'call')
    if texts[builder_at - 8:builder_at] != ['mov eax, dword ptr [rdi + 8]', 'lea rcx, [rsp + 0x70]',
                                            'mov qword ptr [rsp + 0x48], rcx', 'mov dword ptr [rsp + 0x28], eax',
                                            'lea rax, [rbp - 0x60]', 'mov qword ptr [rsp + 0x20], rax',
                                            'mov r9d, esi', 'lea rdx, [rsp + 0x48]']:
        raise SystemExit(f'runner {rva:#x}: the builder is not handed the functor at [rsp + 0x70]')
    # The functor: +0 the counter (begin), +8 the descriptor's first 16 bytes, +0x18 its last 16 (end, threads,
    # grain, mode), +0x28 the list slot's address (rbp = rsp + 0x100, so [rbp - 0x68] is [rsp + 0x98]).
    for line in ('mov eax, dword ptr [rdi + 0xc]', 'mov dword ptr [rsp + 0x70], eax', 'movups xmm0, xmmword ptr [rdi]',
                 'movups xmmword ptr [rsp + 0x78], xmm0', 'movups xmm1, xmmword ptr [rdi + 0x10]',
                 'movups xmmword ptr [rbp - 0x78], xmm1', 'lea rbp, [rsp - 0x210]', 'sub rsp, 0x310'):
        if line not in texts:
            raise SystemExit(f'runner {rva:#x}: functor line missing: {line}')
    return call_target(ops[builder_at + 1]), len(calls)


def body_from_builder(binary, builder):
    """The builder's job templates store one vtable; its run slot (+0x10) is `mov rcx, [rcx + 8]; jmp body`."""
    base = binary.pe.OPTIONAL_HEADER.ImageBase
    templates = {call_target(i) for i in instructions(binary, builder) if call_target(i)}
    vtables = set()
    for t in templates:
        span = binary.enclosing(t)
        if not span or span[0] != t:
            continue
        for i in instructions(binary, t):
            target = rip_target(i)
            if i.mnemonic == 'lea' and target and binary.read(target + 0x10, 8):
                slot = struct.unpack('<Q', binary.read(target + 0x10, 8))[0] - base
                if 0 < slot < 0x8000000 and binary.read(slot, 4) == b'\x48\x8b\x49\x08' and binary.read(slot + 4, 1) == b'\xe9':
                    vtables.add((target, slot))
    vtable, thunk = one(vtables, 'job vtable whose run slot is `mov rcx, [rcx + 8]; jmp body`')
    body = thunk + 9 + struct.unpack('<i', binary.read(thunk + 5, 4))[0]
    return vtable, thunk, body


def body_facts(binary, rva):
    ops = instructions(binary, rva)
    texts = plain(ops)
    for line in ('mov r14, rcx', 'mov r15d, dword ptr [rcx + 0x18]', 'mov r13d, dword ptr [rcx + 0x20]',
                 'lock xadd dword ptr [r14], ebx', 'mov r12, qword ptr [r14 + 0x28]'):
        if line not in texts:
            raise SystemExit(f'body {rva:#x}: line missing: {line}')
    reads = [k for k, t in enumerate(texts) if re.search(r'\br12\b', t)]
    item = [k for k in reads if texts[k] == 'mov rax, qword ptr [r12]']
    if len(item) != 1 or not follows(texts, item[0], ITEM_CALL):
        raise SystemExit(f'body {rva:#x}: the list is read other than as data[i] before slot +0x40')
    k = item[0]
    record = texts[k - 4:k]
    if ops[k - 3].mnemonic != 'call' or record[2:] != ['movsxd rcx, ebx', 'mov dword ptr [rax + 0x10], ebx']:
        raise SystemExit(f'body {rva:#x}: the index record is not written before the item\'s call: {record}')
    getter = call_target(ops[k - 3])
    return getter


def primary(binary, rva):
    """The routine an address lies in: the first entry of its unwind chain (a chained entry continues its parent)."""
    span = binary.enclosing(rva)
    if not span:
        return None
    begin = span[0]
    table = getattr(binary, 'unwind_by_begin', None)
    if table is None:
        table = binary.unwind_by_begin = {x.struct.BeginAddress: x.struct.UnwindData
                                          for x in binary.pe.DIRECTORY_ENTRY_EXCEPTION}
    unwind = table[begin]
    for _ in range(8):
        head = binary.read(unwind, 4)
        if not (head[0] >> 3) & 4:  # UNW_FLAG_CHAININFO
            break
        at = unwind + 4 + 2 * ((head[2] + 1) & ~1)
        begin, _end, unwind = struct.unpack('<III', binary.read(at, 12))
    return begin


def index_record_users(binary, getter):
    """Every call of the getter: those that write the index (+0x10) right after, and the routines that read it. Only
    the engine's log-line builder may read it, and it prints it as `[i%u]`."""
    text_rva, text = text_section(binary)
    writes, readers = 0, set()
    for h in find_all(text_rva, text, b'\xe8\0\0\0\0', [True, False, False, False, False]):
        if h + 5 + struct.unpack('<i', binary.read(h + 1, 4))[0] != getter:
            continue
        after = [text_of(i) for i in list(binary.cs.disasm(binary.read(h, 64), h))[1:8]]
        use = next((t for t in after if '[rax + 0x10]' in t), None)
        if use and re.fullmatch(r'mov dword ptr \[rax \+ 0x10\], \w+', use):
            writes += 1
        elif use and re.fullmatch(r'mov \w+, dword ptr \[rax \+ 0x10\]', use):
            readers.add(primary(binary, h))
        else:
            raise SystemExit(f'index record: an unreviewed use after {h:#x}: {after}')
    if writes < 100 or len(readers) != 1:
        raise SystemExit(f'index record: {writes} writes and readers {sorted(map(hex, readers))} (expected >= 100, one)')
    reader = readers.pop()
    prefixes = set()
    for begin, end in binary.functions:
        if abs(begin - reader) < 0x10000 and primary(binary, begin) == reader:
            for i in binary.cs.disasm(binary.read(begin, end - begin), begin):
                target = rip_target(i)
                if i.mnemonic == 'lea' and target and binary.read(target, 6) == b'[i%u]\0':
                    prefixes.add(target)
    if len(prefixes) != 1:
        raise SystemExit(f'index record: its reader {reader:#x} does not print it as [i%u]')
    return writes, reader


def discover(binary, manifest, shapes=None):
    """The section's facts. With `shapes` (a dict), the three shape hashes are recorded there instead of checked."""
    phase = next(p for p in manifest['phase_map']['phases'] if p['name'] == 'tick/ai')
    ai_phase = int(phase['routine']['rva'], 16)
    ops = instructions(binary, ai_phase)
    texts = plain(ops)
    sites = []
    for k, i in enumerate(ops):
        if (i.mnemonic == 'call' and texts[k - 1] == f'mov rcx, qword ptr [r13 + {LIST:#x}]' and
                texts[k - 4] == f'mov edx, dword ptr [r13 + {COUNT:#x}]' and
                texts[k + 1] == f'mov r12, qword ptr [r13 + {LIST:#x}]' and
                texts[k + 2] == f'movsxd rax, dword ptr [r13 + {COUNT:#x}]'):
            sites.append((i.address, call_target(i)))
    site, dispatcher = one(sites, 'the AI phase\'s call of the dispatcher with its list (and its own walk after)')
    if shapes is not None:
        shapes['dispatcher'] = shape_hash(binary, dispatcher)
    elif shape_hash(binary, dispatcher) != DISPATCHER_SHAPE:
        raise SystemExit(f'dispatcher {dispatcher:#x}: not the reviewed instructions')
    runner, switches = dispatcher_facts(binary, dispatcher)
    if shapes is not None:
        shapes['runner'] = shape_hash(binary, runner)
    elif shape_hash(binary, runner) != RUNNER_SHAPE:
        raise SystemExit(f'runner {runner:#x}: not the reviewed instructions')
    builder, runner_calls = runner_facts(binary, runner)
    vtable, thunk, body = body_from_builder(binary, builder)
    if shapes is not None:
        shapes['body'] = shape_hash(binary, body)
    elif shape_hash(binary, body) != BODY_SHAPE:
        raise SystemExit(f'body {body:#x}: not the reviewed instructions')
    getter = body_facts(binary, body)
    writes, reader = index_record_users(binary, getter)
    callers = sum(1 for h in find_all(*text_section(binary), b'\xe8\0\0\0\0', [True, False, False, False, False])
                  if h + 5 + struct.unpack('<i', binary.read(h + 1, 4))[0] == dispatcher)
    if callers != 1:
        raise SystemExit(f'dispatcher {dispatcher:#x}: {callers} direct calls (expected the AI phase\'s one)')
    return dict(ai_phase=hex(ai_phase), call_site=hex(site), list_offset=hex(LIST), count_offset=hex(COUNT),
                dispatcher=routine_record(binary, dispatcher), runner=routine_record(binary, runner),
                body=routine_record(binary, body), task_builder=hex(builder), job_vtable=hex(vtable),
                job_run_thunk=hex(thunk), index_getter=hex(getter), index_writes=writes, index_reader=hex(reader),
                **switches)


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
    parser.add_argument('--fixture', type=Path, help='write ai_item_order.bin into this folder')
    parser.add_argument('--shapes', action='store_true', help='print the three shape hashes (review aid)')
    args = parser.parse_args()
    manifest = json.loads(args.manifest.read_text(encoding='utf-8'))
    try:
        binary = Binary(args.exe, expected_sha256=manifest['executable']['sha256'])
    except ValueError as error:
        raise SystemExit(str(error))
    if args.shapes:
        shapes = {}
        discover(binary, manifest, shapes)
        for name, value in shapes.items():
            print(name, value)
        return
    found = discover(binary, manifest)
    if args.write:
        manifest[SECTION] = dict(note=NOTE, **found)
        ending = '\r\n' if b'\r\n' in args.manifest.read_bytes()[:4096] else '\n'
        args.manifest.write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8', newline=ending)
        print(f'{SECTION}: wrote the section into {args.manifest}')
    elif strip_notes(manifest.get(SECTION)) != found:
        raise SystemExit(f'{SECTION}: the manifest differs from the instructions')
    if args.fixture:
        # ai_item_order.bin: b'SMTAIO01'; the routine count (1, the dispatcher); per routine: rva, size, bytes, the
        # external count, then per external its kind (0 call, 1 jump, 2 rip, 3 gs), offset and target. The test runs
        # the dispatcher at its RVA with a stand-in at every call target.
        kinds = dict(call=0, jump=1, rip=2, gs=3)
        data = bytearray(b'SMTAIO01')
        blocks = [found['dispatcher']]
        data += struct.pack('<I', len(blocks))
        for b in blocks:
            rva, size = int(b['rva'], 16), b['size']
            data += struct.pack('<QI', rva, size) + binary.read(rva, size) + struct.pack('<I', len(b['externals']))
            for e in b['externals']:
                data += struct.pack('<IIQ', kinds[e['kind']], int(e['offset'], 16), int(e['target'], 16))
        args.fixture.mkdir(parents=True, exist_ok=True)
        (args.fixture / 'ai_item_order.bin').write_bytes(bytes(data))
        (args.fixture / 'ai_item_order_fixture.json').write_text(json.dumps(
            dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                 fixture='ai_item_order.bin', sha256=hashlib.sha256(data).hexdigest(), routines=len(blocks)),
            indent=2) + '\n', encoding='utf-8', newline='\n')
        print(f'Wrote ai_item_order.bin with {len(blocks)} routine; game was not launched')
    print(f'{SECTION}: dispatcher {found["dispatcher"]["rva"]} (called at {found["call_site"]}), runner '
          f'{found["runner"]["rva"]}, body {found["body"]["rva"]} through {found["job_run_thunk"]}; index record '
          f'written at {found["index_writes"]} sites, printed by {found["index_reader"]}; switches '
          f'{found["debug_flag"]}, {found["task_threads_flag"]}, {found["ticks_per_turn"]}')


if __name__ == '__main__':
    main()
