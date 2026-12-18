"""The ship designer's best-component search and the component weight it asks for each candidate, proven from the
instructions for the feature component_weights (second mask word). Static only; the game is never launched.

    python tools/component_weights.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json
    python tools/component_weights.py ... --write                         writes the manifest section
    python tools/component_weights.py ... --fixture research/private/<id>  writes component_weights.bin

What the engine does (4.6.1; research/Offload Framework.md, *Script triggers at a call site that only reads*):

- The weight (4.6.1 0x722980, 4.6.0 0x721960): (template, out, scope) -> out. It is the one routine that names both
  "component_template." and ".ai_weight". When the script profiler's flag is clear it goes straight to the template's
  `ai_weight` block (template + 0x860) and the weight block's evaluation (`lea rcx,[r14+0x860] ; mov r8,r15 ;
  mov rdx,rsi ; call`), then returns `out`. Only the profiler's path, when the flag is set, writes anything else.
- The search (4.6.1 0xe56130): the one direct caller of the weight whose instructions have the reviewed shape
  (BEST_SHAPE). Its loop takes each candidate of a list (`[list + 0x50]`, `[list + 0x5c]` of them), asks its weight
  into `[rbp + 0x20]` with the scope of its third argument, skips a candidate whose weight is not positive, runs its
  other checks on the rest and keeps the best. Nothing in the loop writes the list or the scope.
- The engine's own AI update runs this search on its workers (bench runs I and L: 0xe56130 under 0xcc5780), so the
  weights are already evaluated concurrently there, for different countries at once.

Three runs become mid-routine hooks; each is whole instructions, 5 to 16 bytes, moves no rsp, and no branch of the
routine lands inside it:
    fork   `mov rbx,[rbp+0xb8] ; mov rsi,[rbp+0xb0]`              before the loop, the list in r12, the scope known
    serve  `mov r12,[rax+rcx*8] ; mov rcx,r12 ; mov [rbp+0x30],r12`  right before `call weight`
    check  `cmp qword ptr [rbp+0x20],0 ; jle SKIP`                 right after it
REVIEWED_LINES names every line the layout in src/component_weights.hpp was read from. The engine's parallel-for (the
clock's phase_map entry) is carried with the section: the feature never forks on a stack that holds it.

The fixture component_weights.bin holds the search and the weight, each with its unwind entry and unwind data, so the
test's fake image unwinds through them as the game's does, and the parallel-for's bytes for the code check.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

import capstone
from capstone import x86

from binary_query import Binary
from code_patches import rip_users, text_section
from extract_test_kernels import externals

SECTION = 'component_weights'
NOTE = ('The ship designer\'s best-component search (best), the component weight it asks per candidate (weight), the '
        'three runs its mid-routine hooks replace, where they resume, the script profiler\'s flag and the engine\'s '
        'parallel-for. Proven by tools/component_weights.py.')
LITERALS = (b'component_template.', b'.ai_weight')
# The routines' instructions, globals and callees named by order (normalized below). The weight's is the same on
# every build; the search's is one of REVIEWED_BEST_SHAPES.
REVIEWED_BEST_SHAPES = (
    '9b7f3b418fa0e33a21eecb371767ea64b635e7e47517228abdac09685beccfe1',   # 4.6.0, 4.6.1
    # 4.6.2: the same instructions at the same offsets; the country grew 0x40 bytes, so the search's four reads of
    # it before the loop (+0x66, +0x6d, +0x8a, +0x91) are 0x40 higher. No reviewed line names them.
    'a5a3ecd5d9796106b1016e3f64f7024a149f5289d3ba70077fb5e21391c7a119',
)
REVIEWED_WEIGHT_SHAPE = '5750d519c3a6afae798e72c6d7e0addb7ffe1efcfb6f79a14d2dc7fdab8d47a4'
BEST_RUNS = dict(fork=(0x188, 14), serve=(0x1af, 11), check=(0x1bf, 11))
BEST_POINTS = dict(fork_resume=0x196, weight_call=0x1ba, after_call=0x1bf, check_next=0x1ca, check_skip=0x79a)
LOOP_HEAD, LOOP_STEP = 0x1a0, 0x7b9     # the loop's first instruction and its `jl` back to it

# The lines the layout was read from: (routine, offset, normalized instruction). Globals and callees are named by their
# order of first appearance in the routine (G0, E1, ...); inner branches by their target's offset.
REVIEWED_LINES = (
    # The search's frame: the four argument homes, eight pushes, 0x88 more, rbp = rsp + 0x30. So [rbp + 0xa0] is the
    # list (rcx), [rbp + 0xb0] the scope (r8), [rbp + 0xb8] the fourth argument.
    ('best', 0x0, 'mov qword ptr [rsp + 0x20], r9'), ('best', 0x5, 'mov qword ptr [rsp + 0x18], r8'),
    ('best', 0xa, 'mov qword ptr [rsp + 0x10], rdx'), ('best', 0xf, 'mov qword ptr [rsp + 8], rcx'),
    ('best', 0x14, 'push rbp'), ('best', 0x15, 'push rbx'), ('best', 0x16, 'push rsi'), ('best', 0x17, 'push rdi'),
    ('best', 0x18, 'push r12'), ('best', 0x1a, 'push r13'), ('best', 0x1c, 'push r14'), ('best', 0x1e, 'push r15'),
    ('best', 0x20, 'sub rsp, 0x88'), ('best', 0x27, 'lea rbp, [rsp + 0x30]'), ('best', 0x32, 'mov r12, rcx'),
    # The candidates: their count, and the loop that runs only when there is one.
    ('best', 0x10c, 'mov ebx, dword ptr [r12 + 0x5c]'), ('best', 0x11f, 'mov r8, qword ptr [r12 + 0x50]'),
    ('best', 0x176, 'xor eax, eax'), ('best', 0x178, 'mov dword ptr [rbp + 0x14], eax'),
    ('best', 0x17b, 'lea r15, [rsp + 0x30]'),
    ('best', 0x180, 'test ebx, ebx'), ('best', 0x182, 'jle +0x7c4'),
    # The fork run, then the loop head: the index, the weight's out and scope, the candidate, the call.
    ('best', 0x188, 'mov rbx, qword ptr [rbp + 0xb8]'), ('best', 0x18f, 'mov rsi, qword ptr [rbp + 0xb0]'),
    ('best', 0x1a0, 'movsxd rcx, eax'), ('best', 0x1a3, 'lea rdx, [rbp + 0x20]'),
    ('best', 0x1a7, 'mov rax, qword ptr [r12 + 0x50]'), ('best', 0x1ac, 'mov r8, rsi'),
    ('best', 0x1af, 'mov r12, qword ptr [rax + rcx*8]'), ('best', 0x1b3, 'mov rcx, r12'),
    ('best', 0x1b6, 'mov qword ptr [rbp + 0x30], r12'),
    ('best', 0x1bf, 'cmp qword ptr [rbp + 0x20], 0'), ('best', 0x1c4, 'jle +0x79a'),
    ('best', 0x1ca, 'mov eax, dword ptr [rbp + 0xd8]'), ('best', 0x79a, 'mov rcx, qword ptr [rbp + 8]'),
    # The loop's step: the index in [rbp + 0x14], the list back in r12, the count compared again.
    ('best', 0x79e, 'mov eax, dword ptr [rbp + 0x14]'), ('best', 0x7a1, 'mov r12, qword ptr [rbp + 0xa0]'),
    ('best', 0x7a8, 'inc eax'), ('best', 0x7b1, 'mov dword ptr [rbp + 0x14], eax'),
    ('best', 0x7b4, 'cmp eax, dword ptr [r12 + 0x5c]'), ('best', 0x7b9, 'jl +0x1a0'),
    # The weight: its arguments kept, the profiler's flag, and the path when it is clear.
    ('weight', 0x20, 'mov r15, r8'), ('weight', 0x23, 'mov rsi, rdx'), ('weight', 0x26, 'mov r14, rcx'),
    ('weight', 0x34, 'cmp byte ptr [G0], dil'), ('weight', 0x3b, 'je +0x161'),
    ('weight', 0x161, 'lea rcx, [r14 + 0x860]'), ('weight', 0x168, 'mov r8, r15'), ('weight', 0x16b, 'mov rdx, rsi'),
    ('weight', 0x174, 'test rdi, rdi'), ('weight', 0x181, 'mov rax, rsi'),
)
# The scope's header the feature compares around every pass: what the AI weight cache's scope key reads.
SCOPE_HEADER = 0x88


def rip_target(ins):
    for op in ins.operands:
        if op.type == capstone.CS_OP_MEM and op.mem.base == x86.X86_REG_RIP:
            return ins.address + ins.size + op.mem.disp
    return None


def normalized(binary, begin, end):
    """The routine's instructions with each global and callee named by its order of first appearance (G0, E1, ...) and
    each inner branch by its target's offset: (lines as {offset: text}, names as {name: address}, instructions)."""
    ins = list(binary.cs.disasm(binary.read(begin, end - begin), begin))
    if sum(i.size for i in ins) != end - begin:
        raise SystemExit(f'{begin:#x}: incomplete decode')
    names, lines = {}, {}
    for i in ins:
        text = f'{i.mnemonic} {i.op_str}'.strip()
        target = rip_target(i)
        if target is not None:
            name = names.setdefault(target, f'G{len(names)}')
            a = text.index('[rip')
            text = text[:a] + f'[{name}]' + text[text.index(']', a) + 1:]
        elif (i.mnemonic.startswith('j') or i.mnemonic == 'call') and i.operands[0].type == capstone.CS_OP_IMM:
            goal = i.operands[0].imm
            if begin <= goal < end:
                text = f'{i.mnemonic} +{goal - begin:#x}'
            else:
                text = f'{i.mnemonic} EXT' + names.setdefault(goal, f'E{len(names)}')
        lines[i.address - begin] = text
    return lines, {name: address for address, name in names.items()}, ins


def shape(lines):
    return hashlib.sha256('\n'.join(lines[k] for k in sorted(lines)).encode()).hexdigest()


def describe(binary, rva, size):
    code = binary.read(rva, size)
    return dict(rva=hex(rva), size=size, sha256=hashlib.sha256(code).hexdigest(),
                externals=[dict(kind=k, offset=hex(o), target=hex(t)) for k, o, t in externals(binary, code, rva)])


def literal_rvas(binary, text):
    """Every place the literal ends a NUL-terminated string (the linker may merge it into a longer one's tail)."""
    found, at = [], binary.data.find(text + b'\0')
    while at >= 0:
        found.append(binary.pe.get_rva_from_offset(at))
        at = binary.data.find(text + b'\0', at + 1)
    return found


def users(binary, text_rva, text, literal):
    out = set()
    for rva in literal_rvas(binary, literal):
        for r, _, _ in rip_users(binary, text_rva, text, rva):
            span = binary.enclosing(r)
            if span:
                out.add(span)
    return out


def direct_calls(binary, text_rva, text, target):
    """Addresses of the decoded `call rel32` instructions to `target`."""
    sites = []
    k = text.find(b'\xe8')
    while k >= 0:
        if k + 5 <= len(text) and text_rva + k + 5 + struct.unpack_from('<i', text, k + 1)[0] == target:
            at = text_rva + k
            span = binary.enclosing(at)
            if span and any(i.address == at for i in binary.cs.disasm(binary.read(span[0], span[1] - span[0]), span[0])):
                sites.append(at)
        k = text.find(b'\xe8', k + 1)
    return sites


def check_run(name, begin, ins, offset, length):
    """The run is whole instructions that do not move rsp, and no branch of the routine lands inside it."""
    inside = [i for i in ins if offset <= i.address - begin < offset + length]
    if not inside or inside[0].address - begin != offset or sum(i.size for i in inside) != length or not 5 <= length <= 16:
        raise SystemExit(f'{name}: the run is not whole instructions of 5 to 16 bytes')
    for i in inside:
        if i.mnemonic in ('push', 'pop', 'call', 'ret', 'enter', 'leave') or \
                (i.operands and i.operands[0].type == capstone.CS_OP_REG and i.operands[0].reg == x86.X86_REG_RSP):
            raise SystemExit(f'{name}: the run moves rsp at {i.address:#x}')
    for i in ins:
        if (i.mnemonic.startswith('j') or i.mnemonic == 'call') and i.operands and \
                i.operands[0].type == capstone.CS_OP_IMM and offset < i.operands[0].imm - begin < offset + length:
            raise SystemExit(f'{name}: the branch at {i.address:#x} lands inside the run')


def unwind_entry(binary, rva):
    """The function table entry whose range holds `rva`, as (begin, end, unwind data rva), and the unwind data's bytes
    (its header, its codes, and a chained entry when there is one)."""
    for e in binary.pe.DIRECTORY_ENTRY_EXCEPTION:
        s = e.struct
        if s.BeginAddress <= rva < s.EndAddress:
            raw = binary.read(s.UnwindData, 4)
            codes = raw[2]
            size = 4 + 2 * ((codes + 1) & ~1)
            flags = raw[0] >> 3
            if flags & 4:
                size += 12                      # the chained RUNTIME_FUNCTION
            elif flags & 3:
                size += 4                       # the handler's RVA (its data is not needed to unwind)
            return (s.BeginAddress, s.EndAddress, s.UnwindData), binary.read(s.UnwindData, size)
    raise SystemExit(f'{rva:#x}: no function table entry')


def discover(binary, manifest):
    text_rva, text = text_section(binary)
    both = users(binary, text_rva, text, LITERALS[0]) & users(binary, text_rva, text, LITERALS[1])
    if len(both) != 1:
        raise SystemExit(f'weight: {len(both)} routines name both {LITERALS[0]!r} and {LITERALS[1]!r} (expected 1)')
    weight, weight_end = both.pop()
    wlines, wnames, wins = normalized(binary, weight, weight_end)
    calls = direct_calls(binary, text_rva, text, weight)
    found = []
    for c in calls:
        span = binary.enclosing(c)
        lines, names, ins = normalized(binary, span[0], span[1])
        if shape(lines) in REVIEWED_BEST_SHAPES:
            found.append((span, lines, names, ins, c))
    if len(found) != 1:
        raise SystemExit(f'best: {len(found)} callers of the weight have the reviewed shape (expected 1)')
    (best, best_end), blines, bnames, bins, call = found[0]
    for routine, offset, expected in REVIEWED_LINES:
        got = (blines if routine == 'best' else wlines).get(offset)
        if got != expected:
            raise SystemExit(f'{routine}+{offset:#x}: reviewed `{expected}`, found `{got}`')
    if call != best + BEST_POINTS['weight_call'] or [c for c in calls if best <= c < best_end] != [call]:
        raise SystemExit('best: the weight is called other than once, at the reviewed place')
    shapes = dict(best=shape(blines), weight=shape(wlines))
    if shapes['best'] not in REVIEWED_BEST_SHAPES or shapes['weight'] != REVIEWED_WEIGHT_SHAPE:
        raise SystemExit('the routines do not have the reviewed shape; review tools/component_weights.py')
    # The weight block's call on the profiler's clear path, and nothing else the weight reaches on that path.
    block_call = next(i for i in wins if i.address == weight + 0x16e)
    if block_call.mnemonic != 'call' or block_call.operands[0].type != capstone.CS_OP_IMM:
        raise SystemExit('weight+0x16e: not the weight block\'s direct call')
    # The weight block is the routine the AI weight cache hooks (its weight_factor): both sides of every comparison go
    # through the same hook.
    factor = manifest.get('ai_weight_cache', {}).get('weight_factor', {}).get('rva')
    if factor is None or int(factor, 16) != block_call.operands[0].imm:
        raise SystemExit('weight: its block is not the AI weight cache\'s reviewed weight_factor')
    phase = next((p for p in manifest.get('phase_map', {}).get('phases', []) if p.get('name') == 'parallel_for'), None)
    if not phase:
        raise SystemExit('the manifest has no reviewed parallel-for (phase_map)')
    pf = phase['routine']
    pf_rva = int(pf['rva'], 16)
    if hashlib.sha256(binary.read(pf_rva, pf['size'])).hexdigest() != pf['sha256']:
        raise SystemExit('the parallel-for does not hold its reviewed bytes')
    scope = manifest.get('ai_weight_cache', {})
    if scope.get('scope_parameter_count') != '0x84' or scope.get('scope_targets') != '0x48':
        raise SystemExit('the scope layout differs from the reviewed one (ai_weight_cache): review SCOPE_HEADER')
    result = dict(best=describe(binary, best, best_end - best), weight=describe(binary, weight, weight_end - weight),
                  parallel_for=dict(rva=pf['rva'], size=pf['size'], sha256=pf['sha256']),
                  shape=shapes, profiler_flag_global=hex(wnames['G0']), weight_block=hex(block_call.operands[0].imm),
                  scope_header=hex(SCOPE_HEADER))
    # Every call of the search reaches its loop through the fork: the only branch into the stretch from the fork's end to
    # the loop head is the loop's own step.
    fork_end = BEST_RUNS['fork'][0] + BEST_RUNS['fork'][1]
    into = [i.address - best for i in bins if (i.mnemonic.startswith('j') or i.mnemonic == 'call') and i.operands and
            i.operands[0].type == capstone.CS_OP_IMM and best + fork_end <= i.operands[0].imm <= best + LOOP_HEAD]
    if into != [LOOP_STEP]:
        raise SystemExit(f'best: the loop is entered other than through the fork and its own step ({into})')
    for key, (offset, length) in BEST_RUNS.items():
        check_run(f'best.{key}', best, bins, offset, length)
        result[key] = dict(site=hex(best + offset), length=length, original=binary.read(best + offset, length).hex())
    for key, offset in BEST_POINTS.items():
        if offset not in blines:
            raise SystemExit(f'best.{key}: +{offset:#x} is not an instruction')
        result[key] = hex(best + offset)
    return result


def strip_notes(section):
    return {k: v for k, v in (section or {}).items() if k != 'note'}


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--exe', required=True)
    parser.add_argument('--manifest', required=True, type=Path)
    parser.add_argument('--write', action='store_true', help='write the manifest section')
    parser.add_argument('--fixture', type=Path, help='write component_weights.bin into this folder')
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
        # component_weights.bin: b'SMTCWT01'; the routine count; per routine (best, weight, parallel_for): rva, size,
        # bytes, its function table entry (begin, end, unwind rva), the unwind data's size and bytes, the external count,
        # then per external its kind (0 call, 1 jump, 2 rip, 3 gs), offset and target. The parallel-for is carried for
        # its hash check only (the test runs a stand-in over it), so its externals are not listed.
        kinds = dict(call=0, jump=1, rip=2, gs=3)
        data = bytearray(b'SMTCWT01')
        blocks = [found['best'], found['weight'], dict(found['parallel_for'], externals=[])]
        data += struct.pack('<I', len(blocks))
        for b in blocks:
            rva, size = int(b['rva'], 16), b['size']
            (begin, end, unwind), unwind_bytes = unwind_entry(binary, rva)
            if begin != rva:
                raise SystemExit(f'{rva:#x}: its function table entry begins elsewhere')
            data += struct.pack('<QI', rva, size) + binary.read(rva, size)
            data += struct.pack('<IIII', begin, end, unwind, len(unwind_bytes)) + unwind_bytes
            data += struct.pack('<I', len(b['externals']))
            for e in b['externals']:
                data += struct.pack('<IIQ', kinds[e['kind']], int(e['offset'], 16), int(e['target'], 16))
        args.fixture.mkdir(parents=True, exist_ok=True)
        (args.fixture / 'component_weights.bin').write_bytes(bytes(data))
        (args.fixture / 'component_weights_fixture.json').write_text(json.dumps(
            dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                 fixture='component_weights.bin', sha256=hashlib.sha256(data).hexdigest(), routines=len(blocks)),
            indent=2) + '\n', encoding='utf-8', newline='\n')
        print(f'Wrote component_weights.bin with {len(blocks)} routines; game was not launched')
    print(f'{SECTION}: best {found["best"]["rva"]} ({found["best"]["size"]} bytes), weight {found["weight"]["rva"]}, '
          f'profiler flag {found["profiler_flag_global"]}, parallel-for {found["parallel_for"]["rva"]}; '
          f'shapes {found["shape"]["best"][:12]} {found["shape"]["weight"][:12]}')


if __name__ == '__main__':
    main()
