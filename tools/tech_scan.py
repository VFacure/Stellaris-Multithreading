"""The research alternatives' scan and the can-research check it asks per tech, proven from the instructions for the
feature tech_scan (second mask word). Static only; the game is never launched.

    python tools/tech_scan.py --exe <stellaris.exe> --expected-sha256 <hash> --output <report.json>
    python tools/tech_scan.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json --write
    python tools/tech_scan.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json --output <dir>

What the engine does (4.6.1; research/Offload Framework.md, *Item 6, decoded (run I)*):

- The scan (4.6.1 0x8fe530, 4.6.0 0x8fcf40): the one routine naming technology_status.cpp whose instructions, with every
  global and callee named by its order of appearance, hash to one of SCAN_SHAPES. Its arguments are the country's technology
  status, an area and a reroll flag. When the area has too few alternatives left it builds the area's tech list, marks
  the current alternatives (0xff) in per-tech bytes on its stack, and loops over the list: a tech that is marked (unless
  the scan rerolls) or flagged never (bit 2) is passed over; for any other the loop asks the can-research check
  (CALL), then reads two of the status's lists, asks the weight (WEIGHT_CALL) and keeps the tech's index and weight in
  two more arrays on its stack. After the loop it draws the new alternatives with the shared random generator.
- The check (4.6.1 0x85b090, 4.6.0 0x8599f0): the scan's callee at CALL, of CHECK_SHAPE. (tech, country, tooltip).
- The daily refresh (4.6.1 0x8f9a70): the scan's direct caller of one of DAILY_SHAPES, which calls it at DAILY_CALL.

Rules, checked on the executable:

- The runs the mid-routine hooks replace are whole instructions, 5 to 16 bytes, do not move rsp, and no branch of the
  scan lands inside one:
    fork   `movsxd rax,dword ptr [rbp+0x94] ; mov r14,qword ptr [rbp+0x88]`   the loop's set-up: the list's count, entries
    serve  `xor r8d,r8d ; mov rdx,qword ptr [rdi+0x10] ; mov rcx,rbx`        the check's arguments
    check  `test al,al ; je SKIPPED`                                           right after the check's call
- Every path from the scan's entry to the loop's head passes the fork run (a walk from the entry that stops at the fork
  never reaches the head), so a pass is begun (or dropped) for every call that runs the loop. On every path from the
  marks' `lea rsi` to the fork nothing writes rsi, so the fork hands the workers the marks.
- The loop (every instruction reachable from its head without leaving at LOOP_EXIT) writes memory only through rbp,
  rsi, r12 and r15 (the frame and the three arrays its set-up placed on the stack), never the frame's list, status or
  flag slots, and calls only the check and the weight.
- The check, with no tooltip (r8 zero) and the script profiler's flag clear: every instruction it can reach writes only
  its stack, and calls only its two validity virtuals, the tech's potential, the queue and researched tests, the
  prerequisites and the tier count (CHECK_CALLS). Those are the routines the engine's AI update already runs on its
  workers (run I's capture: the potential and the prerequisites under the AI's research planner).
- The daily refresh calls the scan at DAILY_CALL; it has one direct caller (the country daily update), which has one
  direct caller (the game's daily update); no instruction or data word points at either routine, so neither runs as a
  task of an engine pass. With --write the two are checked against the clock's phase map (day/countries, tick/day).
REVIEWED_LINES names every line the layout in src/tech_scan.hpp was read from.

The fixture tech_scan.bin holds the scan, the check, the scan's stack probe (__chkstk) and its flag test (a leaf the
scan relies on to keep rcx), each with its externals: the test runs the two leaves for real.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

import capstone
from capstone import x86

from binary_query import Binary
from code_patches import rip_users, string_rva, text_section
from ship_step_skip import callee_at, extent
from strike_craft_speed import check_run, describe, direct_callers, normalized, shape

SECTION = 'tech_scan'
ANCHOR = 'C:\\mnt\\gsg\\stellaris\\augustus\\augustus\\source\\technology_status.cpp'
SCAN_SHAPES = (
    '3188c0a250928c43ce4d3a1ecaa71a74c69f3703ff4bcba8739a37c7ae19658d',   # 4.6.0, 4.6.1
    # 4.6.2: the same instructions at the same offsets; the country grew 0x40 bytes, so the three reads of its
    # technology lists outside the hooks' runs (+0x166, +0x17f, +0x2c3) are 0x40 higher, and one source line moved.
    'a7c4eb0798eae5a08d1608cdf3032021273d57f8f76ed370efecea6d8bc8b1e3',
)
CHECK_SHAPE = '863622af5ed4c0622acbabc211cde5494663550afb7863c3a1e23d9615345894'
DAILY_SHAPES = (
    '14990b5a86f10d39a0685f9c762cf47ee399a287a93f4b7890eea4307e95e51f',   # 4.6.0, 4.6.1
    # 4.6.2: the same instructions, the scan still called at DAILY_CALL; every read of the country's fields is 0x40
    # higher (the country grew 0x40 bytes below 0x28f0).
    'c3bd59f5987eca05cda779e63ed50845fc6efa865083e65c52c9aff8c09b138e',
)

# The scan.
FORK, SERVE, CHECK = (0x209, 14), (0x25b, 10), (0x26a, 8)
FORK_RESUME, CALL, PASSED, SKIPPED = 0x217, 0x265, 0x272, 0x47f
LOOP_HEAD, LOOP_EXIT = 0x230, 0x48c
MARKS_SET = 0x124               # after `lea rsi, [rsp + 0x20]`: rsi holds the marks from here to the fork
WEIGHT_CALL, CHKSTK_CALL, FLAG_TEST_CALL = 0x391, 0x117, 0x543
# The draw loop's flag test: a leaf without unwind data that keeps rcx, which the scan relies on between two calls.
FLAG_TEST_LINES = ('mov eax, dword ptr [rcx]', 'and eax, edx', 'cmp eax, edx', 'sete al', 'ret')
LOOP_WRITE_BASES = {x86.X86_REG_RBP, x86.X86_REG_RSI, x86.X86_REG_R12, x86.X86_REG_R15}
FRAME_SLOTS_KEPT = {0x88, 0x94, 0xe8, 0xf0, 0xf8, 0x100}   # never written by the loop
# The check: the branches a null tooltip and a clear profiler flag decide, and the calls left.
CHECK_FRAME, CHECK_PROFILER_TEST, CHECK_PROFILER_FLAG = 0x10, 0x57, 0x50
CHECK_TOOLTIP_TESTS = (0x18c, 0x1fd, 0x2aa, 0x2d1)
CHECK_CLOSE_TEST = 0x32d
CHECK_CALLS = {0x2d: 'tech valid', 0x3f: 'country valid', 0x166: 'potential', 0x180: 'in queue', 0x1f1: 'researched',
               0x29e: 'prerequisites', 0x2c5: 'tier count'}
# The daily refresh.
DAILY_CALL = 0xe69

REVIEWED_LINES = (
    # The scan's frame: three argument homes, eight pushes, 0xc8 more, rbp = rsp + 0x20. So rbp is the entry's rsp less
    # 0xe8: the return address at [rbp+0xe8], the status at [rbp+0xf0], the area at [rbp+0xf8], the flag at [rbp+0x100].
    ('scan', 0x0, 'mov byte ptr [rsp + 0x18], r8b'), ('scan', 0x5, 'mov byte ptr [rsp + 0x10], dl'),
    ('scan', 0x9, 'mov qword ptr [rsp + 8], rcx'), ('scan', 0xe, 'push rbp'), ('scan', 0xf, 'push rbx'),
    ('scan', 0x10, 'push rsi'), ('scan', 0x11, 'push rdi'), ('scan', 0x12, 'push r12'), ('scan', 0x14, 'push r13'),
    ('scan', 0x16, 'push r14'), ('scan', 0x18, 'push r15'), ('scan', 0x1a, 'sub rsp, 0xc8'),
    ('scan', 0x21, 'lea rbp, [rsp + 0x20]'),
    # The area's list is built into the frame at +0x80: entries at +0x88, count at +0x94.
    ('scan', 0xda, 'lea rdx, [rbp + 0x80]'),
    # The marks: one byte per tech on the stack, in rsi, zeroed, then 0xff for each alternative.
    ('scan', 0x11c, 'sub rsp, rax'), ('scan', 0x11f, 'lea rsi, [rsp + 0x20]'),
    ('scan', 0x14c, 'mov byte ptr [rax + rsi], 0xff'),
    # The two arrays the loop fills: the indices in rdi (then r12), the weights in r15.
    ('scan', 0x1d4, 'lea rdi, [rsp + 0x20]'), ('scan', 0x200, 'lea r15, [rsp + 0x20]'),
    # The fork run, then the loop's end pointer.
    ('scan', 0x209, 'movsxd rax, dword ptr [rbp + 0x94]'), ('scan', 0x210, 'mov r14, qword ptr [rbp + 0x88]'),
    ('scan', 0x217, 'lea r13, [r14 + rax*8]'), ('scan', 0x224, 'mov r12, rdi'),
    ('scan', 0x227, 'mov rdi, qword ptr [rbp + 0xf0]'),
    # The loop's head: the tech, the mark test unless the flag is set, the never flag.
    ('scan', 0x230, 'mov rbx, qword ptr [r14]'), ('scan', 0x233, 'cmp byte ptr [rbp + 0x100], 0'),
    ('scan', 0x23a, 'jne +0x24a'), ('scan', 0x23c, 'movsxd rax, dword ptr [rbx + 8]'),
    ('scan', 0x240, 'cmp byte ptr [rax + rsi], 0xff'), ('scan', 0x244, 'je +0x47f'),
    ('scan', 0x24a, 'mov eax, dword ptr [rbx + 0xa60]'), ('scan', 0x250, 'shr eax, 2'), ('scan', 0x253, 'test al, 1'),
    ('scan', 0x255, 'jne +0x47f'),
    # The serve run, the check's call, the check run.
    ('scan', 0x25b, 'xor r8d, r8d'), ('scan', 0x25e, 'mov rdx, qword ptr [rdi + 0x10]'), ('scan', 0x262, 'mov rcx, rbx'),
    ('scan', 0x26a, 'test al, al'), ('scan', 0x26c, 'je +0x47f'), ('scan', 0x272, 'xor r9d, r9d'),
    # The weight's call, the reload of the status, and the loop's step.
    ('scan', 0x387, 'mov r8, rbx'), ('scan', 0x38a, 'lea rdx, [rbp + 0x30]'), ('scan', 0x38e, 'mov rcx, r10'),
    ('scan', 0x478, 'mov rdi, qword ptr [rbp + 0xf0]'), ('scan', 0x47f, 'add r14, 8'), ('scan', 0x483, 'cmp r14, r13'),
    ('scan', 0x486, 'jne +0x230'),
    # The check: its arguments kept, the profiler's flag, the tooltip tests.
    ('check', 0x1c, 'mov r14, r8'), ('check', 0x1f, 'mov r13, rdx'), ('check', 0x22, 'mov rsi, rcx'),
    ('check', 0x4a, 'mov ebx, edi'), ('check', 0x50, 'cmp byte ptr [G0], dil'), ('check', 0x57, 'je +0x160'),
    ('check', 0x189, 'test r14, r14'), ('check', 0x18c, 'je +0x327'), ('check', 0x1fa, 'test r14, r14'),
    ('check', 0x1fd, 'je +0x327'), ('check', 0x2a7, 'test r14, r14'), ('check', 0x2aa, 'je +0x327'),
    ('check', 0x2ce, 'test r14, r14'), ('check', 0x2d1, 'je +0x327'), ('check', 0x32a, 'test rbx, rbx'),
    ('check', 0x32d, 'je +0x337'),
)


def reviewed(binary, begin, end, expected, label):
    lines, names, ins = normalized(binary, begin, end)
    if expected and shape(lines) != expected:
        raise SystemExit(f'{label}: its instructions do not have the reviewed shape ({shape(lines)}); review tools/tech_scan.py')
    return lines, names, ins


def jump_target(i):
    op = i.operands[0]
    return op.imm if op.type == capstone.CS_OP_IMM else None


def walk(begin, ins, start, stops=(), forced=None):
    """Offsets reachable from `start`, not through any offset in `stops`. `forced` maps a branch's offset to True
    (always taken) or False (never). A return or a jump out of the routine ends a path."""
    forced = forced or {}
    by_offset = {i.address - begin: i for i in ins}
    reached, todo = set(), [start]
    while todo:
        offset = todo.pop()
        if offset in reached or offset in stops:
            continue
        if offset not in by_offset:
            raise SystemExit(f'+{offset:#x} is reached but is not an instruction')
        reached.add(offset)
        i = by_offset[offset]
        if i.mnemonic in ('ret', 'int3'):
            continue
        after = offset + i.size
        if i.mnemonic.startswith('j'):
            goal = jump_target(i)
            if goal is None:
                raise SystemExit(f'+{offset:#x}: an indirect jump the proof cannot follow')
            take = forced.get(offset)
            inside = by_offset.get(goal - begin) is not None
            if take is not False and inside:
                todo.append(goal - begin)
            if i.mnemonic != 'jmp' and take is not True:
                todo.append(after)
            continue
        todo.append(after)
    return reached, by_offset


def writes(i):
    return [op for op in i.operands if op.type == capstone.CS_OP_MEM and op.access & capstone.CS_AC_WRITE]


def prove_scan(scan, ins):
    # Every path from the entry to the loop's head passes the fork run.
    reached, _ = walk(scan, ins, 0, stops={FORK[0]})
    if LOOP_HEAD in reached:
        raise SystemExit('scan: a path reaches the loop without passing the fork run')
    # rsi, the marks the fork hands the workers, is not changed on any path from its `lea` to the fork.
    between, by_offset = walk(scan, ins, MARKS_SET, stops={FORK[0]})
    for offset in sorted(between):
        _, written = by_offset[offset].regs_access()
        if any(by_offset[offset].reg_name(r) in ('rsi', 'esi', 'si', 'sil') for r in written):
            raise SystemExit(f'scan+{offset:#x}: rsi changes between the marks and the fork')
    loop, by_offset = walk(scan, ins, LOOP_HEAD, stops={LOOP_EXIT})
    if FORK[0] in loop or LOOP_HEAD not in loop or SKIPPED not in loop:
        raise SystemExit('scan: the loop is not the reviewed one')
    calls = set()
    for offset in sorted(loop):
        i = by_offset[offset]
        if i.mnemonic == 'call':
            calls.add(offset)
        for op in writes(i):
            regs = {op.mem.base, op.mem.index} - {x86.X86_REG_INVALID}
            if not regs & LOOP_WRITE_BASES or not regs <= LOOP_WRITE_BASES | {x86.X86_REG_RAX}:
                raise SystemExit(f'scan+{offset:#x}: the loop writes through another register')
            if regs == {x86.X86_REG_RBP} and op.mem.disp in FRAME_SLOTS_KEPT:
                raise SystemExit(f'scan+{offset:#x}: the loop writes a frame slot the hooks read')
        for op in i.operands:
            if op.type == capstone.CS_OP_REG and op.access & capstone.CS_AC_WRITE and \
                    op.reg in (x86.X86_REG_RBP, x86.X86_REG_RSI, x86.X86_REG_RSP):
                raise SystemExit(f'scan+{offset:#x}: the loop changes rbp, rsi or rsp')
    if calls != {CALL, WEIGHT_CALL}:
        raise SystemExit(f'scan: the loop calls {sorted(hex(c) for c in calls)}, not only the check and the weight')
    return len(loop)


def prove_check(check, ins):
    forced = {CHECK_PROFILER_TEST: True, CHECK_CLOSE_TEST: True, **{t: True for t in CHECK_TOOLTIP_TESTS}}
    reached, by_offset = walk(check, ins, 0, forced=forced)
    calls = set()
    for offset in sorted(reached):
        i = by_offset[offset]
        if i.mnemonic == 'call':
            calls.add(offset)
        for op in writes(i):
            if op.mem.base not in (x86.X86_REG_RSP, x86.X86_REG_RBP):
                raise SystemExit(f'check+{offset:#x}: a write outside the stack with no tooltip and the profiler off')
        if offset != CHECK_FRAME and i.mnemonic != 'pop' and any(op.type == capstone.CS_OP_REG and op.reg == x86.X86_REG_RBP and
                                         op.access & capstone.CS_AC_WRITE for op in i.operands):
            raise SystemExit(f'check+{offset:#x}: rbp changes after the prologue')
    if calls != set(CHECK_CALLS):
        raise SystemExit(f'check: with no tooltip and the profiler off it calls {sorted(hex(c) for c in calls)}')
    return len(reached)


def pointers_to(binary, text_rva, text, rva):
    """Instructions with a RIP-relative operand naming `rva`, and 8-byte data words holding its address."""
    found = [hex(r[0]) for r in rip_users(binary, text_rva, text, rva)]
    word = struct.pack('<Q', binary.pe.OPTIONAL_HEADER.ImageBase + rva)
    at = binary.data.find(word)
    while at >= 0:
        found.append(f'data@{at:#x}')
        at = binary.data.find(word, at + 1)
    return found


def main_discovery(binary):
    text_rva, text = text_section(binary)
    anchor = string_rva(binary, ANCHOR)
    users = sorted({binary.enclosing(r[0])[0] for r in rip_users(binary, text_rva, text, anchor) if binary.enclosing(r[0])})
    scans = []
    for begin in users:
        lines, _, _ = normalized(binary, begin, extent(binary, begin))
        if shape(lines) in SCAN_SHAPES:
            scans.append(begin)
    if len(scans) != 1:
        raise SystemExit(f'scan: {len(scans)} routines naming technology_status.cpp have the reviewed shape (expected 1)')
    scan, = scans
    scan_end = extent(binary, scan)
    slines, snames, sins = normalized(binary, scan, scan_end)
    can_research = callee_at(slines, snames, CALL, 'scan')
    check_end = extent(binary, can_research)
    clines, cnames, cins = normalized(binary, can_research, check_end)
    if shape(clines) != CHECK_SHAPE:
        raise SystemExit(f'check: its instructions do not have the reviewed shape ({shape(clines)})')
    tables = dict(scan=slines, check=clines)
    for owner, offset, expected in REVIEWED_LINES:
        got = tables[owner].get(offset)
        if got != expected:
            raise SystemExit(f'{owner}+{offset:#x}: reviewed `{expected}`, found `{got}`')
    loop_instructions = prove_scan(scan, sins)
    check_instructions = prove_check(can_research, cins)
    chkstk = callee_at(slines, snames, CHKSTK_CALL, 'scan')
    flag_test = callee_at(slines, snames, FLAG_TEST_CALL, 'scan')
    flag_lines = [f'{i.mnemonic} {i.op_str}'.strip() for i in binary.cs.disasm(binary.read(flag_test, 10), flag_test)]
    if tuple(flag_lines) != FLAG_TEST_LINES:
        raise SystemExit(f'flag test: {flag_lines} is not the reviewed leaf')

    # The daily refresh: the one direct caller of the scan of the reviewed shape.
    dailies = []
    for site in direct_callers(binary, text_rva, text, scan):
        begin = binary.enclosing(site)[0]
        dlines, _, _ = normalized(binary, begin, extent(binary, begin))
        if site - begin == DAILY_CALL and shape(dlines) in DAILY_SHAPES:
            dailies.append((begin, shape(dlines)))
    if len(dailies) != 1:
        raise SystemExit(f'daily refresh: {len(dailies)} callers of the scan call it at +{DAILY_CALL:#x} with the reviewed shape')
    (daily, daily_shape), = dailies
    # Its caller and its caller's caller: one direct call each, and nothing else points at either.
    chain, routine = [], daily
    for _ in range(2):
        sites = direct_callers(binary, text_rva, text, routine)
        if len(sites) != 1:
            raise SystemExit(f'{routine:#x}: {len(sites)} direct callers (expected 1)')
        others = pointers_to(binary, text_rva, text, routine)
        if others:
            raise SystemExit(f'{routine:#x}: pointed at by {others[:4]}')
        routine = binary.enclosing(sites[0])[0]
        chain.append(routine)
    result = dict(scan=describe(binary, scan, scan_end - scan),
                  can_research=describe(binary, can_research, check_end - can_research),
                  chkstk=describe(binary, chkstk, extent(binary, chkstk) - chkstk),
                  flag_test=describe(binary, flag_test, 10),
                  shape=dict(scan=shape(slines), can_research=shape(clines), daily=daily_shape),
                  daily_refresh=hex(daily), daily_return=hex(daily + DAILY_CALL + 5),
                  country_daily_update=hex(chain[0]), game_daily_update=hex(chain[1]),
                  profiler_flag_global=hex(cnames['G0']),
                  loop_instructions=loop_instructions, check_instructions=check_instructions)
    for key, (offset, length) in dict(fork=FORK, serve=SERVE, check=CHECK).items():
        check_run(f'scan.{key}', scan, slines, sins, offset, length)
        result[key] = dict(site=hex(scan + offset), length=length, original=binary.read(scan + offset, length).hex())
    for key, offset in dict(fork_resume=FORK_RESUME, call=CALL, passed=PASSED, skipped=SKIPPED).items():
        if offset not in slines:
            raise SystemExit(f'scan.{key}: +{offset:#x} is not an instruction')
        result[key] = hex(scan + offset)
    if not slines[CALL].startswith('call EXT') or not slines[WEIGHT_CALL].startswith('call EXT'):
        raise SystemExit('scan: the check and the weight are not called where the review says')
    return result


KIND_CODES = dict(call=0, jump=1, rip=2, gs=3)
FIXTURE_ROUTINES = ('scan', 'can_research', 'chkstk', 'flag_test')
REVIEWED_KEYS = ('shape', 'daily_refresh', 'daily_return', 'profiler_flag_global', 'fork', 'serve', 'check',
                 'fork_resume', 'call', 'passed', 'skipped')
NOTE = ('Second mask word, bit 59. Every day each country refreshes its research alternatives (DAILY) one area at a '
        'time through the scan (SCAN). When an area has too few alternatives left, the scan walks every tech of the '
        'area and asks the can-research check (CHECK: the potential trigger, the queue, what is researched, the '
        'prerequisites and the previous tier) for each tech that is not already an alternative. The feature computes '
        'those checks on the worker pool before the loop (fork run FORK), and the loop takes each answer instead of '
        'calling (serve run SERVE); on engine-checked passes the engine asks every check and each answer is compared '
        '(check run CHECKRUN). Only the daily refresh\'s call on the main thread forks, never with the script '
        'profiler on. The weight, the draws and every write stay the engine\'s. Off by default until its first bench. '
        'Proof: tests/tech_scan_test.cpp, discovery: tools/tech_scan.py.')


def phase_routine(manifest, name):
    for phase in manifest.get('phase_map', {}).get('phases', []):
        if phase['name'] == name:
            return phase['routine']['rva']
    raise SystemExit(f'the phase map has no {name}')


def write_manifest(binary, manifest_path):
    raw = manifest_path.read_bytes().decode('utf-8')
    manifest = json.loads(raw)
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    found = main_discovery(binary)
    if found['country_daily_update'] != phase_routine(manifest, 'day/countries') or \
            found['game_daily_update'] != phase_routine(manifest, 'tick/day'):
        raise SystemExit('the daily refresh is not called from the clock\'s day/countries under tick/day')
    manifest[SECTION] = found
    note = NOTE
    for key, value in (('(DAILY)', f'({found["daily_refresh"]})'), ('(SCAN)', f'({found["scan"]["rva"]})'),
                       ('(CHECK:', f'({found["can_research"]["rva"]}:'), ('FORK)', f'{found["fork"]["site"]})'),
                       ('SERVE)', f'{found["serve"]["site"]})'), ('CHECKRUN)', f'{found["check"]["site"]})')):
        note = note.replace(key, value)
    manifest['features'][SECTION] = dict(bit=2**59, word=2, state='standalone passed', note=note)
    text = json.dumps(manifest, indent=2) + '\n'
    if '\r\n' in raw:
        text = text.replace('\n', '\r\n')    # a CRLF manifest stays CRLF, so no other line changes
    manifest_path.write_bytes(text.encode('utf-8'))
    print(f'{manifest_path}: tech_scan written (scan {found["scan"]["rva"]}, check {found["can_research"]["rva"]}, '
          f'daily refresh {found["daily_refresh"]})')


def fixture(binary, manifest_path, output):
    """tech_scan.bin: b'SMTTSC01'; the routine count; per routine (scan, can_research, chkstk, flag_test): rva, size,
    bytes, the external count, then per external its kind (0 call, 1 jump, 2 rip, 3 gs), offset and target."""
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    stored = manifest[SECTION]
    found = main_discovery(binary)
    for key in REVIEWED_KEYS + FIXTURE_ROUTINES:
        if stored[key] != found[key]:
            raise SystemExit(f'tech_scan.{key}: the reviewed manifest says {stored[key]}, the code {found[key]}')
    data = bytearray(b'SMTTSC01' + struct.pack('<I', len(FIXTURE_ROUTINES)))
    for name in FIXTURE_ROUTINES:
        r = stored[name]
        rva, size = int(r['rva'], 16), r['size']
        data += struct.pack('<QI', rva, size) + binary.read(rva, size) + struct.pack('<I', len(r['externals']))
        for e in r['externals']:
            data += struct.pack('<IIQ', KIND_CODES[e['kind']], int(e['offset'], 16), int(e['target'], 16))
    output.mkdir(parents=True, exist_ok=True)
    (output / 'tech_scan.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='tech_scan.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'tech_scan_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print('Wrote tech_scan.bin; game was not launched')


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
                  tech_scan=result)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'scan {result["scan"]["rva"]}, check {result["can_research"]["rva"]}, daily refresh {result["daily_refresh"]}, '
          f'loop {result["loop_instructions"]} and check {result["check_instructions"]} instructions; wrote {args.output}')


if __name__ == '__main__':
    main()
