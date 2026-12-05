"""The engine's range split and its task wait, and every call of the split with the code that takes its descriptor,
proven from the instructions for the feature pass_grain (second mask word). Static only; the game is never launched.

    python tools/pass_grain.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json
    python tools/pass_grain.py ... --write                    writes the manifest section
    python tools/pass_grain.py ... --fixture research/private/<id>   writes pass_grain.bin

What the engine does (4.6.1; research/Offload Framework.md, The passes' tails, decoded):

- The range split (4.6.1 0x1d0aa50, 4.6.0 0x1d03350) fills a 0x20-byte descriptor for a parallel pass over the items
  [begin, end): the pool (+0x0, the pool global unless the caller names one), the priority group (+0x8), begin (+0xc),
  end (+0x10), the threads (+0x14: the group's worker count plus one, read from the pool), the grain (+0x18) and the
  mode (+0x1c). The mode sets the grain from the items per thread: mode 0 one chunk per thread, mode 1 a third of that,
  mode 2 a seventh, each at least 1; mode 3 a grain of 1; mode 4 a grain of -1 (the pass runs serially). It returns the
  descriptor. Its instructions are pinned below (SPLIT_SHAPE), the same on both builds.
- The code that takes the descriptor sizes its tasks from it and never from the grain alone. Three shapes, each proven
  at the call sites that use it:
  - a runner, inline after the call or in a callee (the strike craft pass 0x91d7b0 inline): the tasks are the smaller
    of ceil((end - begin) / grain) and the threads (`idiv dword ptr [d + 0x18]`, then `cmp dword ptr [d + 0x14], eax;
    cmovl`). With any grain at most the engine's own, that count is the threads whenever the engine's is.
  - a frame-smoothing loop (the template's instances, 0x354400 and its kind): the tasks are the smaller of the pool's
    normal count plus one and the threads (`mov eax, [pool + count]; inc eax; mov esi, [rcx + 0x14]; cmp; cmovl`).
  - a serial loop over [begin, end) (no grain at all).
  Each task then claims chunks of `grain` items from one shared counter (`lock xadd [task], grain`, the strike craft
  body 0x91e570) until the counter passes the end. The grain is the size of one claim and nothing else.
- The task wait (4.6.1 0x171bc0) waits for one task a worker holds: it spins with `pause` (a backoff up to 512) for 30
  rounds, then calls SwitchToThread until the task's state byte (+0x4c behind the handle's +0x10) reads done. Each pass
  calls it once per task, after the calling thread has run its own share. Its instructions are pinned (WAIT_SHAPE).

A call site is allowed when the code after it (the next 40 instructions of its routine, and every routine called
there) holds a runner or a frame-smoothing loop of the shapes above. The others keep the engine's grain.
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

SECTION = 'pass_grain'
NOTE = ('Feature pass_grain. Checked by tools/pass_grain.py; see research/Offload Framework.md, The passes\' tails, '
        'decoded.')
WINDOW = 40  # instructions after a split call searched for the code that takes its descriptor

# The split, normalised: RIP displacements as X, branches as offsets from the routine's start.
SPLIT_SHAPE = [
    'mov qword ptr [rsp + 8], rbx', 'mov qword ptr [rsp + 0x10], rsi', 'mov qword ptr [rsp + 0x18], rdi',
    'mov rbx, qword ptr [rip + X]', 'mov r11, rcx', 'mov r10, qword ptr [rsp + 0x30]', 'mov edi, r8d', 'mov esi, r9d',
    'mov rax, qword ptr [r10]', 'test rax, rax', 'cmovne rbx, rax', 'mov qword ptr [rcx], rbx',
    'mov ecx, dword ptr [r10 + 8]', 'mov dword ptr [r11 + 0x10], r8d', 'mov r8d, 1', 'mov dword ptr [r11 + 8], ecx',
    'mov dword ptr [r11 + 0xc], edx', 'test rbx, rbx', 'jne +0x51', 'mov ecx, r8d', 'jmp +0x79', 'cmp ecx, 2',
    'jne +0x5d', 'mov eax, 0x3c8', 'jmp +0x73', 'mov eax, 0x6c8', 'cmp ecx, r8d', 'je +0x73', 'test ecx, ecx',
    'mov r9d, 0x9c8', 'cmove eax, r9d', 'mov ecx, dword ptr [rax + rbx]', 'nop', 'inc ecx', 'sub edi, edx',
    'mov dword ptr [r11 + 0x14], ecx', 'mov eax, edi', 'cdq', 'idiv ecx', 'mov edx, esi', 'mov r9d, eax',
    'test esi, esi', 'je +0xdf', 'sub edx, r8d', 'je +0xc7', 'sub edx, r8d', 'je +0xa9', 'sub edx, r8d', 'je +0xe6',
    'cmp edx, r8d', 'jne +0xe6', 'mov r8d, 0xffffffff', 'jmp +0xe6', 'mov eax, 0x92492493', 'imul r9d',
    'add edx, r9d', 'sar edx, 2', 'mov eax, edx', 'shr eax, 0x1f', 'add edx, eax', 'cmp edx, r8d',
    'cmovg r8d, edx', 'jmp +0xe6', 'mov eax, 0x55555556', 'imul r9d', 'mov eax, edx', 'shr eax, 0x1f',
    'add edx, eax', 'cmp edx, r8d', 'cmovg r8d, edx', 'jmp +0xe6', 'cmp r9d, r8d', 'cmovg r8d, r9d',
    'mov rbx, qword ptr [rsp + 8]', 'mov rax, r11', 'mov rdi, qword ptr [rsp + 0x18]', 'mov dword ptr [r11 + 0x1c], esi',
    'mov rsi, qword ptr [rsp + 0x10]', 'mov dword ptr [r11 + 0x18], r8d', 'ret']
# The task wait, normalised the same way; its one external call is the SwitchToThread import thunk.
WAIT_SHAPE = [
    'push rbx', 'sub rsp, 0x20', 'mov rbx, qword ptr [rcx + 0x10]', 'test rbx, rbx', 'je +0x81',
    'movzx eax, byte ptr [rbx + 0x4c]', 'cmp al, 2', 'je +0x81', 'xor edx, edx', 'lea ecx, [rdx + 1]',
    'nop dword ptr [rax]', 'movzx eax, byte ptr [rbx + 0x4c]', 'sub al, 2', 'cmp al, 1', 'jbe +0x5d', 'cmp edx, 0x1e',
    'jae +0x5d', 'cmp ecx, 0x200', 'jae +0x4b', 'lea ecx, [rdx + 1]', 'mov eax, 1', 'shl eax, cl', 'mov ecx, 0x200',
    'cmp eax, ecx', 'cmovb ecx, eax', 'test ecx, ecx', 'je +0x59', 'mov eax, ecx', 'pause', 'sub rax, 1', 'jne +0x51',
    'inc edx', 'jmp +0x20', 'movzx eax, byte ptr [rbx + 0x4c]', 'sub al, 2', 'cmp al, 1', 'jbe +0x81',
    'nop word ptr [rax + rax]', 'movzx eax, byte ptr [rbx + 0x4c]', 'sub al, 2', 'cmp al, 1', 'jbe +0x81',
    'call SwitchToThread', 'jmp +0x70', 'add rsp, 0x20', 'pop rbx', 'ret']
# The descriptor's fields, as the split writes them (SPLIT_SHAPE) and the DLL reads them (pass_grain.hpp).
DESCRIPTOR = dict(begin=0xc, end=0x10, threads=0x14, grain=0x18, mode=0x1c, size=0x20)


def text_of(ins):
    return f'{ins.mnemonic} {ins.op_str}'.strip()


def instructions(binary, rva):
    start, size = routine_of(binary, rva)
    return list(binary.cs.disasm(binary.read(start, size), start))


def rel32(binary, at):
    return at + 4 + struct.unpack('<i', binary.read(at, 4))[0]


def normalised(binary, start, names):
    start, size = routine_of(binary, start, trim_tables=True)
    out = []
    for ins in binary.cs.disasm(binary.read(start, size), start):
        t = re.sub(r'rip \+ 0x[0-9a-f]+', 'rip + X', text_of(ins))
        if ins.mnemonic.startswith('j') or ins.mnemonic == 'call':
            if ins.operands[0].type == 2:
                target = ins.operands[0].imm
                inside = start <= target < start + size
                t = f'{ins.mnemonic} ' + (f'+{target - start:#x}' if inside else names.get(target, 'EXTERNAL'))
        out.append(t)
    return out


def routine_record(binary, rva):
    start, size = routine_of(binary, rva, trim_tables=True)
    if start != rva:
        raise SystemExit(f'{rva:#x}: not a routine start')
    code = binary.read(start, size)
    return dict(rva=hex(start), size=size, sha256=hashlib.sha256(code).hexdigest(),
                externals=[dict(kind=k, offset=hex(o), target=hex(t)) for k, o, t in externals(binary, code, start)])


def one(found, what):
    if len(found) != 1:
        raise SystemExit(f'{what}: {len(found)} matches (expected 1)')
    return next(iter(found))


def runner_cap(seq):
    """`idiv dword ptr [d + 0x18]`, then within 10 instructions `lea y, [d + 0x14]`, `cmp dword ptr [y], eax`, `cmovl`."""
    texts = [text_of(i) for i in seq]
    for j, t in enumerate(texts):
        m = re.fullmatch(r'idiv dword ptr \[(\w+) \+ 0x18\]', t)
        if not m:
            continue
        window = texts[j:j + 10]
        lea = [re.fullmatch(rf'lea (\w+), \[{m.group(1)} \+ 0x14\]', w) for w in window]
        cmp = [re.fullmatch(r'cmp dword ptr \[(\w+)\], eax', w) for w in window]
        if (any(lea) and any(c and c.group(1) in {x.group(1) for x in lea if x} for c in cmp) and
                any(w.startswith('cmovl ') for w in window)):
            return True
    return False


def loop_cap(seq, count_offset):
    """`mov eax, dword ptr [rax + count]; inc eax; mov r, dword ptr [rcx + 0x14]; cmp eax, r; cmovl r, eax`."""
    texts = [text_of(i) for i in seq]
    for j, t in enumerate(texts):
        if t != f'mov eax, dword ptr [rax + {count_offset:#x}]':
            continue
        window = texts[j + 1:j + 7]
        load = [re.fullmatch(r'mov (\w+), dword ptr \[rcx \+ 0x14\]', w) for w in window]
        regs = {x.group(1) for x in load if x}
        if ('inc eax' in window and regs and any(f'cmp eax, {r}' in window and f'cmovl {r}, eax' in window for r in regs)):
            return True
    return False


def discover(binary, manifest):
    text_rva, text = text_section(binary)
    threads = manifest.get('engine_task_threads')
    if not threads:
        raise SystemExit('pass_grain: the manifest has no engine_task_threads section (the pool global and its count)')
    pool, count = int(threads['pool_global'], 16), int(threads['count_offset'], 16)
    # The split: the one routine holding both magic divisor loads (`mov eax, 0x55555556` for /3, `mov eax, 0x92492493`
    # for /7) and a read of the pool global, with the reviewed instructions.
    thirds = {binary.enclosing(h)[0] for h in find_all(text_rva, text, b'\xb8\x56\x55\x55\x55') if binary.enclosing(h)}
    sevenths = {binary.enclosing(h)[0] for h in find_all(text_rva, text, b'\xb8\x93\x24\x49\x92') if binary.enclosing(h)}
    candidates = []
    for r in sorted(thirds & sevenths):
        ops = instructions(binary, r)
        reads = [i for i in ops if any(op.type == 3 and op.mem.base == 41 and i.address + i.size + op.mem.disp == pool
                                       for op in i.operands)]
        if reads and len(ops) < 120:
            candidates.append(r)
    split = one(candidates, 'range split (both divisors and the pool global)')
    if normalised(binary, split, {}) != SPLIT_SHAPE:
        raise SystemExit(f'range split {split:#x}: not the reviewed instructions')
    split_record = routine_record(binary, split)
    if [(e['kind'], int(e['target'], 16)) for e in split_record['externals']] != [('rip', pool)]:
        raise SystemExit('range split: its one external is not the pool global')
    # The task wait: the routine of the reviewed instructions whose one call is the SwitchToThread import thunk.
    binary.pe.parse_data_directories(directories=[__import__('pefile').DIRECTORY_ENTRY['IMAGE_DIRECTORY_ENTRY_IMPORT']])
    base = binary.pe.OPTIONAL_HEADER.ImageBase
    slots = {imp.address - base for e in binary.pe.DIRECTORY_ENTRY_IMPORT for imp in e.imports
             if imp.name == b'SwitchToThread' and e.dll.lower() == b'kernel32.dll'}
    slot = one(slots, 'SwitchToThread import')
    thunks = set()
    for prefix in (b'\x48\xff\x25', b'\xff\x25'):
        for h in find_all(text_rva, text, prefix + b'\0' * 4, [True] * len(prefix) + [False] * 4):
            if rel32(binary, h + len(prefix)) == slot:
                thunks.add(h)
    thunks -= {h + 1 for h in thunks}  # `ff 25` inside a `48 ff 25` thunk is the same jump
    thunk = one(thunks, 'SwitchToThread import thunk')
    waits = set()
    for h in find_all(text_rva, text, b'\xe8\0\0\0\0', [True, False, False, False, False]):
        if rel32(binary, h + 1) != thunk:
            continue
        span = binary.enclosing(h)
        if span and normalised(binary, span[0], {thunk: 'SwitchToThread'}) == WAIT_SHAPE:
            waits.add(span[0])
    wait = one(waits, 'task wait (the reviewed instructions calling SwitchToThread)')
    wait_record = routine_record(binary, wait)
    if [(e['kind'], int(e['target'], 16)) for e in wait_record['externals']] != [('call', thunk)]:
        raise SystemExit('task wait: its one external is not the SwitchToThread thunk')
    wait_calls = 0
    for h in find_all(text_rva, text, b'\xe8\0\0\0\0', [True, False, False, False, False]):
        if rel32(binary, h + 1) == wait:
            wait_calls += 1
    # Every call of the split: its mode and the code that takes its descriptor.
    kinds = {}

    def callee_kind(target):
        if target not in kinds:
            kind = None
            span = binary.enclosing(target)
            if span and span[0] == target:
                body = instructions(binary, target)[:80]
                kind = 'runner' if runner_cap(body) else 'loop' if loop_cap(body, count) else None
            kinds[target] = kind
        return kinds[target]

    sites = []
    for h in find_all(text_rva, text, b'\xe8\0\0\0\0', [True, False, False, False, False]):
        if rel32(binary, h + 1) != split:
            continue
        span = binary.enclosing(h)
        if not span:
            continue
        ops = instructions(binary, span[0])
        k = next((j for j, i in enumerate(ops) if i.address == h), None)
        if k is None:
            continue
        mode = -1
        for i in reversed(ops[max(0, k - 12):k]):
            t = text_of(i)
            if t.split(',')[0].split(' ')[-1] in ('r9d', 'r9'):
                m = re.fullmatch(r'mov r9d, (\d+)', t)
                mode = int(m.group(1)) if m else 0 if t == 'xor r9d, r9d' else -1
                break
        after = ops[k + 1:k + 1 + WINDOW]
        found = set()
        if runner_cap(after):
            found.add('runner')
        for i in after:
            if i.mnemonic == 'call' and i.operands[0].type == 2:
                kind = callee_kind(i.operands[0].imm)
                if kind:
                    found.add(kind)
        sites.append(dict(site=hex(h), routine=hex(span[0]), mode=mode, takes='+'.join(sorted(found)) or 'unknown'))
    allowed = [s for s in sites if s['takes'] != 'unknown']
    if len(sites) < 40 or len(allowed) < 30:
        raise SystemExit(f'split calls: {len(sites)}, {len(allowed)} allowed (expected at least 40 and 30)')
    return dict(split=split_record, wait=wait_record, switch_thunk=hex(thunk), wait_calls=wait_calls,
                pool_global=hex(pool), count_offset=hex(count), descriptor={k: hex(v) for k, v in DESCRIPTOR.items()},
                calls=len(sites), allowed=len(allowed), sites=sites)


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
    parser.add_argument('--fixture', type=Path, help='write pass_grain.bin into this folder')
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
        # pass_grain.bin: b'SMTPGR01'; the routine count; per routine (split, wait): rva, size, bytes, the external
        # count, then per external its kind (0 call, 1 jump, 2 rip, 3 gs), offset and target. The test runs these bytes
        # at their RVAs with a stand-in at every call target.
        kinds = dict(call=0, jump=1, rip=2, gs=3)
        data = bytearray(b'SMTPGR01')
        blocks = [found['split'], found['wait']]
        data += struct.pack('<I', len(blocks))
        for b in blocks:
            rva, size = int(b['rva'], 16), b['size']
            data += struct.pack('<QI', rva, size) + binary.read(rva, size) + struct.pack('<I', len(b['externals']))
            for e in b['externals']:
                data += struct.pack('<IIQ', kinds[e['kind']], int(e['offset'], 16), int(e['target'], 16))
        args.fixture.mkdir(parents=True, exist_ok=True)
        (args.fixture / 'pass_grain.bin').write_bytes(bytes(data))
        (args.fixture / 'pass_grain_fixture.json').write_text(json.dumps(
            dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                 fixture='pass_grain.bin', sha256=hashlib.sha256(data).hexdigest(), routines=len(blocks)),
            indent=2) + '\n', encoding='utf-8', newline='\n')
        print(f'Wrote pass_grain.bin with {len(blocks)} routines; game was not launched')
    modes = {}
    for s in found['sites']:
        modes[s['mode']] = modes.get(s['mode'], 0) + 1
    print(f'{SECTION}: split {found["split"]["rva"]}, wait {found["wait"]["rva"]} ({found["wait_calls"]} calls); '
          f'{found["calls"]} split calls, {found["allowed"]} allowed; modes {dict(sorted(modes.items()))}')


if __name__ == '__main__':
    main()
