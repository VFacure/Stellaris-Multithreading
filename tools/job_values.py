"""The AI's construction-currency guard and the job routine it asks for every job of every planet, proven from the
instructions for the feature job_values (second mask word). Static only; the game is never launched.

    python tools/job_values.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json
    python tools/job_values.py ... --write                         writes the manifest section
    python tools/job_values.py ... --fixture research/private/<id>  writes job_values.bin

What the engine does (4.6.1; research/Offload Framework.md, *The construction-currency guard*):

- The guard (an interior minister routine, 4.6.1 0xcc9780, 4.6.0 0xcc7e40; the one routine that reads the define
  AI_DEATH_SPIRAL_MONTHS_OF_COVER): (minister). It takes the minister's country (E0) into r12 and [rbp + 0x60] (rbp is
  rsp + 0x100), the main construction currency (E3 over the define AI_MAIN_CONSTRUCTION_CURRENCY) into [rbp + 0x68],
  and from the country's stock, its income and the defines a target. Short of it with too little income (and the AI's
  flag set), it runs the lowering loop; with enough, the raising loop.
- Both loops walk the country's planets (ids at [country + 0x2b40], their count at +0x2b4c), each looked up in the
  planet registry (G11; its null planet G12 when the id is not there). A planet whose vtable at +8 answers false in slot
  1, or whose dword at +0x2c is zero, is passed over; the raising loop also passes over a planet whose lowered jobs sum
  to zero (E21, the reduced-slots routine, which only reads). Then every job of the planet (ids at +0x38, count at
  +0x44, looked up in the job registry G13, else its null job G14): a record is zeroed on the frame ([rsp + 0x70]:
  three counters, the two tables E15 builds at [rbp - 0x78] and [rbp - 0x58], a counter and a flag byte), and the job
  routine (E16) is called with (the job's type at +0x18, 100000, the country, the planet, the planet + 0x170, the
  record). Then the loop reads the second table at the currency's index; when it is positive (and, raising, the stock
  stays above the target without it) it builds a command and checks it (E18, which reads); a checked command is
  allocated (E19) and queued on the AI (E20), and the loop leaves the planet. The record's tables are freed through
  their allocator's slot 2 after every job.
- The job routine (4.6.1 0xc5bf10, 4.6.0 0xc5a5d0): the job type's resource tables with the planet's and the country's
  triggered modifiers, added into the record; its profiler path runs only with the script profiler's flag set. It gets
  nothing of the job but its type. The guard runs inside a country's AI update, on the engine's workers or the main
  thread, so the job routine is already evaluated concurrently there, for different countries at once.

The feature replaces two runs with mid-routine hooks and redirects two direct calls:
    fork_lower   `mov rcx,[rax+0x2b40]` before the lowering loop     lower_call   the lowering loop's job routine call
    fork_raise   `mov rcx,[rax+0x2b40]` before the raising loop      raise_call   the raising loop's job routine call
Each run is whole instructions, 5 to 16 bytes, moves no rsp, and no branch of the routine lands inside it; each loop is
entered only through its fork: no branch from outside a loop lands inside it. REVIEWED_LINES names every line the
layout in src/job_values.hpp was read from.

The fixture job_values.bin holds the guard with its unwind entry, unwind data and externals, so the test runs it at its
own RVA over a model empire, and the job routine's, the constructor's and the reduced-slots routine's bytes for their
hash checks.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

import capstone

from binary_query import Binary
from code_patches import rip_users, text_section
from component_weights import check_run, describe, literal_rvas, normalized, rip_target, shape, unwind_entry

SECTION = 'job_values'
NOTE = ('The construction-currency guard (guard), the job routine it asks for every job (job_value), the resource '
        'table constructor (table_init) and the reduced-slots routine (reduced_slots), the two runs the fork hooks '
        'replace before the two loops and where they resume, the loops\' two direct calls the serve redirects, the planet '
        'and job registries and their null objects, the resource database and the script profiler\'s flag. Proven by '
        'tools/job_values.py.')
DEFINE = 'AI_DEATH_SPIRAL_MONTHS_OF_COVER'
# The routines' instructions, globals and callees named by order (normalized); the same on 4.6.0 and 4.6.1.
REVIEWED_GUARD_SHAPE = 'd54d28a75188609e'
REVIEWED_VALUE_SHAPE = '8cf7be37b3cd53e4'
REVIEWED_INIT_SHAPE = '89eeb1de213982a4'     # the constructor's whole body (both chunks)
REVIEWED_REDUCED_SHAPE = '298ee95105b6d151'  # its whole body (three chunks)
FORKS = dict(fork_lower=(0x35c, 7), fork_raise=(0x658, 7))
RESUMES = dict(lower_resume=0x363, raise_resume=0x65f)
CALLS = dict(lower_call=0x490, raise_call=0x791)
# Each loop's stretch, from its fork's run to its end: no branch from outside lands inside.
LOOPS = dict(fork_lower=(0x35c, 0x628), fork_raise=(0x658, 0x929))
CONSTRUCTOR_CALLS = (0x45c, 0x465, 0x755, 0x75e)
REDUCED_CALL = 0x6e0

# (routine, offset, normalized instruction). Globals and callees are named by their order of first appearance in the
# routine (G0, E1, ...); inner branches by their target's offset.
REVIEWED_LINES = (
    # The guard's frame: rcx's home, eight pushes, rbp = rsp + 0x100 once 0x108 more is taken; the minister in r13.
    ('guard', 0x0, 'mov qword ptr [rsp + 8], rcx'), ('guard', 0x5, 'push rbp'), ('guard', 0x6, 'push rbx'),
    ('guard', 0x7, 'push rsi'), ('guard', 0x8, 'push rdi'), ('guard', 0x9, 'push r12'), ('guard', 0xb, 'push r13'),
    ('guard', 0xd, 'push r14'), ('guard', 0xf, 'push r15'), ('guard', 0x11, 'lea rbp, [rsp - 8]'),
    ('guard', 0x16, 'sub rsp, 0x108'), ('guard', 0x1d, 'mov r13, rcx'),
    # The country into r12 and [rbp + 0x60]; the currency into [rbp + 0x68] (E3 over the define's key, G1).
    ('guard', 0x20, 'call EXTE0'), ('guard', 0x25, 'mov r12, rax'), ('guard', 0x28, 'mov qword ptr [rbp + 0x60], rax'),
    ('guard', 0x2c, 'lea rdx, [G1]'), ('guard', 0x33, 'mov rcx, qword ptr [G2]'), ('guard', 0x3a, 'call EXTE3'),
    ('guard', 0x42, 'mov qword ptr [rbp + 0x68], rax'),
    # The lowering loop: the country again (E0 on the minister), the fork's run, the planets' end.
    ('guard', 0x354, 'mov rcx, r13'), ('guard', 0x357, 'call EXTE0'),
    ('guard', 0x35c, 'mov rcx, qword ptr [rax + 0x2b40]'), ('guard', 0x363, 'mov qword ptr [rbp + 0x58], rcx'),
    ('guard', 0x367, 'movsxd rax, dword ptr [rax + 0x2b4c]'), ('guard', 0x36e, 'lea rax, [rcx + rax*4]'),
    ('guard', 0x372, 'mov qword ptr [rsp + 0x30], rax'), ('guard', 0x377, 'cmp rcx, rax'), ('guard', 0x37a, 'je +0x929'),
    # A planet: the registry's entry when it carries the id, else the null planet; valid, populated; its jobs.
    ('guard', 0x390, 'mov eax, dword ptr [rcx]'), ('guard', 0x392, 'mov r8, qword ptr [G11]'),
    ('guard', 0x3a0, 'and ecx, 0xffffff'), ('guard', 0x3a6, 'cmp ecx, dword ptr [r8 + 0x20]'),
    ('guard', 0x3b1, 'mov rcx, qword ptr [r8 + 0x18]'), ('guard', 0x3b5, 'mov rsi, qword ptr [rcx + rdx*8 + 8]'),
    ('guard', 0x3bf, 'cmp dword ptr [rsi + 0x10], eax'), ('guard', 0x3c4, 'mov rsi, qword ptr [G12]'),
    ('guard', 0x3cb, 'lea rcx, [rsi + 8]'), ('guard', 0x3cf, 'mov rax, qword ptr [rcx]'),
    ('guard', 0x3d2, 'call qword ptr [rax + 8]'), ('guard', 0x3d5, 'test al, al'), ('guard', 0x3d7, 'je +0x60d'),
    ('guard', 0x3dd, 'cmp dword ptr [rsi + 0x2c], 0'), ('guard', 0x3e1, 'je +0x60d'),
    ('guard', 0x3e7, 'mov rdi, qword ptr [rsi + 0x38]'), ('guard', 0x3eb, 'movsxd rax, dword ptr [rsi + 0x44]'),
    # A job: the registry's entry, else the null job; the record zeroed, its two tables built, the call.
    ('guard', 0x410, 'mov eax, dword ptr [rdi]'), ('guard', 0x412, 'mov r8, qword ptr [G13]'),
    ('guard', 0x420, 'and ecx, 0xffffff'), ('guard', 0x426, 'cmp ecx, dword ptr [r8 + 0x20]'),
    ('guard', 0x431, 'mov rcx, qword ptr [r8 + 0x18]'), ('guard', 0x435, 'mov rbx, qword ptr [rcx + rdx*8 + 8]'),
    ('guard', 0x43f, 'cmp dword ptr [rbx + 0x10], eax'), ('guard', 0x444, 'mov rbx, qword ptr [G14]'),
    ('guard', 0x44b, 'xorps xmm0, xmm0'), ('guard', 0x44e, 'movdqa xmmword ptr [rsp + 0x70], xmm0'),
    ('guard', 0x454, 'mov qword ptr [rbp - 0x80], r15'), ('guard', 0x458, 'lea rcx, [rbp - 0x78]'),
    ('guard', 0x45c, 'call EXTE15'), ('guard', 0x461, 'lea rcx, [rbp - 0x58]'), ('guard', 0x465, 'call EXTE15'),
    ('guard', 0x46a, 'mov qword ptr [rbp - 0x38], r15'), ('guard', 0x46e, 'mov byte ptr [rbp - 0x30], 0'),
    ('guard', 0x472, 'lea rax, [rsp + 0x70]'), ('guard', 0x477, 'mov qword ptr [rsp + 0x28], rax'),
    ('guard', 0x47c, 'mov qword ptr [rsp + 0x20], r14'), ('guard', 0x481, 'mov r9, rsi'), ('guard', 0x484, 'mov r8, r12'),
    ('guard', 0x487, 'mov edx, 0x186a0'), ('guard', 0x48c, 'mov rcx, qword ptr [rbx + 0x18]'),
    ('guard', 0x490, 'call EXTE16'), ('guard', 0x495, 'mov rax, qword ptr [rbp + 0x68]'),
    ('guard', 0x499, 'movsxd rdx, dword ptr [rax + 8]'), ('guard', 0x49d, 'mov rax, qword ptr [rbp - 0x58]'),
    ('guard', 0x4a1, 'mov rcx, qword ptr [rax]'), ('guard', 0x4a4, 'cmp qword ptr [rcx + rdx*8], 0'),
    # The command checked (E18), queued (E20) after E19 allocates it; the tables freed through slot 2; next planet.
    ('guard', 0x50a, 'call EXTE18'), ('guard', 0x513, 'lea r14, [rsi + 0x170]'),
    ('guard', 0x51a, 'mov r12, qword ptr [rbp + 0x60]'), ('guard', 0x51e, 'mov rdx, qword ptr [rbp - 0x50]'),
    ('guard', 0x527, 'mov dword ptr [rbp - 0x44], r15d'), ('guard', 0x52b, 'mov rcx, qword ptr [rbp - 0x40]'),
    ('guard', 0x52f, 'mov rax, qword ptr [rcx]'), ('guard', 0x532, 'call qword ptr [rax + 0x10]'),
    ('guard', 0x535, 'mov qword ptr [rbp - 0x50], r15'), ('guard', 0x539, 'mov dword ptr [rbp - 0x48], r15d'),
    ('guard', 0x55c, 'add rdi, 4'), ('guard', 0x569, 'jmp +0x410'), ('guard', 0x584, 'call EXTE19'),
    ('guard', 0x5c9, 'call EXTE20'), ('guard', 0x60d, 'mov rcx, qword ptr [rbp + 0x58]'),
    ('guard', 0x61e, 'mov r12, qword ptr [rbp + 0x60]'), ('guard', 0x622, 'jne +0x390'),
    # The raising loop: the AI's flag cleared before it, the fork's run, the reduced-slots check, the call.
    ('guard', 0x646, 'and dword ptr [rax + 0x560], 0xffffefff'), ('guard', 0x650, 'mov rcx, r13'),
    ('guard', 0x653, 'call EXTE0'), ('guard', 0x658, 'mov rcx, qword ptr [rax + 0x2b40]'),
    ('guard', 0x65f, 'mov qword ptr [rsp + 0x30], rcx'), ('guard', 0x664, 'movsxd rax, dword ptr [rax + 0x2b4c]'),
    ('guard', 0x680, 'mov eax, dword ptr [rcx]'), ('guard', 0x682, 'mov r8, qword ptr [G11]'),
    ('guard', 0x6a5, 'mov r13, qword ptr [rcx + rdx*8 + 8]'), ('guard', 0x6b5, 'mov r13, qword ptr [G12]'),
    ('guard', 0x6bc, 'lea rcx, [r13 + 8]'), ('guard', 0x6c3, 'call qword ptr [rax + 8]'),
    ('guard', 0x6ce, 'cmp dword ptr [r13 + 0x2c], 0'), ('guard', 0x6d9, 'lea rdx, [rbp - 0x10]'),
    ('guard', 0x6dd, 'mov rcx, r13'), ('guard', 0x6e0, 'call EXTE21'), ('guard', 0x6e5, 'cmp qword ptr [rax], 0'),
    ('guard', 0x6ef, 'mov r14, qword ptr [r13 + 0x38]'), ('guard', 0x6f3, 'movsxd rax, dword ptr [r13 + 0x44]'),
    ('guard', 0x70b, 'mov r8, qword ptr [G13]'),
    ('guard', 0x791, 'call EXTE16'), ('guard', 0x8cd, 'call EXTE20'), ('guard', 0x923, 'jne +0x680'),
    # The job routine: its arguments kept (the record at [rbp + 0x388], the scope at [rbp + 0x380]), the profiler's
    # flag before its profiler path, and the end, which adds its tables into the record's.
    ('value', 0x0, 'mov qword ptr [rsp + 0x18], r8'), ('value', 0x5, 'mov qword ptr [rsp + 8], rcx'),
    ('value', 0x15, 'sub rsp, 0x350'), ('value', 0x1c, 'lea rbp, [rsp + 0x30]'), ('value', 0x28, 'mov r13, r9'),
    ('value', 0x2b, 'mov rdi, rdx'), ('value', 0x2e, 'mov r12, rcx'), ('value', 0x30c, 'cmp byte ptr [G12], 0'), ('value', 0x76c, 'mov r15, qword ptr [rbp + 0x388]'),
    ('value', 0xb81, 'mov rax, qword ptr [r15 + 0x18]'), ('value', 0xba9, 'add qword ptr [rcx + r8*8], rax'),
    ('value', 0xbdb, 'mov rax, qword ptr [r15 + 0x38]'), ('value', 0xbe5, 'add qword ptr [rcx + r8*8], rax'),
)
# The constructor and the reduced-slots routine are pinned whole by their shapes (below) and these lines.
REVIEWED_PARTS = (
    # A table: [table] points to its header at table + 8 (data, capacity, length), the allocator at header + 0x10,
    # sized to the resource database's count at +0x64.
    ('init', 0xc, 'lea rbx, [rcx + 8]'), ('init', 0x10, 'mov qword ptr [rbx], rax'),
    ('init', 0x16, 'mov qword ptr [rbx + 8], rax'), ('init', 0x21, 'mov qword ptr [rbx + 0x10], rax'),
    ('init', 0x2c, 'mov qword ptr [rcx], rbx'), ('init', 0x39, 'mov esi, dword ptr [rax + 0x64]'),
    ('init', 0x6e, 'mov dword ptr [rbx + 0xc], esi'),
    # The reduced-slots routine writes only its out word (zeroed, then summed into).
    ('reduced', 0x9, 'mov qword ptr [rdx], 0'), ('reduced', 0x13, 'mov rsi, qword ptr [rcx + 0x38]'),
    ('reduced', 0x9c, 'mov rax, qword ptr [rbx + 0x100]'), ('reduced', 0xa3, 'sub rax, qword ptr [rbx + 0x110]'),
    ('reduced', 0xaa, 'add qword ptr [r14], rax'),
)
SCOPE_OFFSET = 0x170


def define_storage(binary, text_rva, text, name):
    """The storage a define registers: its thunk is `lea r9, [rip+X]; lea rdx, [rip+..]; lea r8, '<name>'`."""
    out = []
    for literal in literal_rvas(binary, name.encode()):
        for site, _, _ in rip_users(binary, text_rva, text, literal):
            head = site - 14
            ins = list(binary.cs.disasm(binary.read(head, 21), head))
            if len(ins) >= 3 and ins[0].mnemonic == 'lea' and ins[0].op_str.startswith('r9,') and \
                    ins[2].address == site and ins[2].op_str.startswith('r8,'):
                out.append(rip_target(ins[0]))
    return out


def whole_body(binary, rva):
    """A routine's start to the end of its last chunk: the function table's spans that follow each other while each
    one's unwind information is chained (UNW_FLAG_CHAININFO) to the one before."""
    span = binary.enclosing(rva)
    if not span or span[0] != rva:
        raise SystemExit(f'{rva:#x}: not the start of a routine')
    end = span[1]
    while True:
        nxt = binary.enclosing(end)
        if not nxt or nxt[0] != end:
            break
        (_, _, unwind), _ = unwind_entry(binary, end)
        if not (binary.read(unwind, 1)[0] >> 3) & 4:
            break
        end = nxt[1]
    return rva, end


def branches_into(ins, begin, lo, hi):
    """Offsets of the branches and calls of `ins` that land in [lo, hi)."""
    return [i.address - begin for i in ins if (i.mnemonic.startswith('j') or i.mnemonic == 'call') and i.operands and
            i.operands[0].type == capstone.CS_OP_IMM and begin + lo <= i.operands[0].imm < begin + hi]


def discover(binary, manifest):
    text_rva, text = text_section(binary)
    stores = define_storage(binary, text_rva, text, DEFINE)
    if len(stores) != 1:
        raise SystemExit(f'{DEFINE}: {len(stores)} storages, not one')
    users = {binary.enclosing(r) for r, _, _ in rip_users(binary, text_rva, text, stores[0])} - {None}
    if len(users) != 1:
        raise SystemExit(f'{DEFINE}: read by {len(users)} routines, not one')
    guard, guard_end = next(iter(users))
    glines, gnames, gins = normalized(binary, guard, guard_end)
    if shape(glines)[:16] != REVIEWED_GUARD_SHAPE:
        raise SystemExit(f'guard {guard:#x}: not the reviewed shape ({shape(glines)[:16]}); review tools/job_values.py')
    if gnames['G10'] != stores[0]:
        raise SystemExit(f'guard: G10 is not the {DEFINE} define')
    value = gnames['E16']
    for key, offset in CALLS.items():
        c = next((i for i in gins if i.address == guard + offset), None)
        if c is None or c.mnemonic != 'call' or c.operands[0].imm != value:
            raise SystemExit(f'guard+{offset:#x}: not a direct call of the job routine')
    for offset in CONSTRUCTOR_CALLS:
        c = next((i for i in gins if i.address == guard + offset), None)
        if c is None or c.operands[0].imm != gnames['E15']:
            raise SystemExit(f'guard+{offset:#x}: not a call of the table constructor')
    vspan = binary.enclosing(value)
    if not vspan or vspan[0] != value:
        raise SystemExit(f'job routine {value:#x}: not the start of a routine')
    vlines, vnames, _ = normalized(binary, *vspan)
    init, init_end = whole_body(binary, gnames['E15'])
    ilines, _, _ = normalized(binary, init, init_end)
    reduced, reduced_end = whole_body(binary, gnames['E21'])
    rlines, _, _ = normalized(binary, reduced, reduced_end)
    shapes = dict(guard=shape(glines)[:16], value=shape(vlines)[:16], init=shape(ilines)[:16],
                  reduced=shape(rlines)[:16])
    reviewed = dict(guard=REVIEWED_GUARD_SHAPE, value=REVIEWED_VALUE_SHAPE, init=REVIEWED_INIT_SHAPE,
                    reduced=REVIEWED_REDUCED_SHAPE)
    if shapes != reviewed:
        raise SystemExit(f'the routines do not have the reviewed shape ({shapes}); review tools/job_values.py')
    by = dict(guard=glines, value=vlines, init=ilines, reduced=rlines)
    for routine, offset, expected in REVIEWED_LINES + REVIEWED_PARTS:
        got = by[routine].get(offset)
        if got != expected:
            raise SystemExit(f'{routine}+{offset:#x}: reviewed `{expected}`, found `{got}`')
    # The job routine names "job." and the two triggered modifier lists; its profiler flag is the component weights'.
    for literal in (b'job.', b'.triggered_country_modifiers', b'.triggered_planet_modifiers'):
        if not any(binary.enclosing(r) == vspan for lit in literal_rvas(binary, literal)
                   for r, _, _ in rip_users(binary, text_rva, text, lit)):
            raise SystemExit(f'job routine: it does not name {literal.decode()!r}')
    flag = manifest.get('component_weights', {}).get('profiler_flag_global')
    if flag is None or int(flag, 16) != vnames['G12']:
        raise SystemExit('the job routine\'s profiler flag is not the component weights\' reviewed one')
    # The planet registry is the colony registry the manifest already reviews (weekly_jobs' job driver reads it).
    colony = manifest.get('weekly_jobs', {}).get('colony_registry_global_rva')
    if colony is not None and int(colony, 16) != gnames['G11']:
        raise SystemExit('guard: G11 is not the reviewed colony registry')
    # Each loop is entered only through its fork: no branch from outside the loop lands inside it, and the stretch
    # from the fork's end to the loop's head is reached only by the loop's own step.
    for fork, (lo, hi) in LOOPS.items():
        outside = [i for i in gins if not (guard + lo <= i.address < guard + hi)]
        if branches_into(outside, guard, lo, hi):
            raise SystemExit(f'guard: a branch from outside lands inside the loop after {fork}')
        check_run(f'guard.{fork}', guard, gins, *FORKS[fork])
    for key, offset in CALLS.items():
        lo, hi = LOOPS['fork_lower' if key == 'lower_call' else 'fork_raise']
        if not lo <= offset < hi:
            raise SystemExit(f'{key}: not inside its loop')
    result = dict(guard=describe(binary, guard, guard_end - guard),
                  job_value=describe(binary, value, vspan[1] - value),
                  table_init=describe(binary, init, init_end - init),
                  reduced_slots=describe(binary, reduced, reduced_end - reduced),
                  shape=shapes, scope_offset=hex(SCOPE_OFFSET))
    for fork, (offset, length) in FORKS.items():
        result[fork] = dict(site=hex(guard + offset), length=length, original=binary.read(guard + offset, length).hex())
    for key, offset in RESUMES.items():
        result[key] = hex(guard + offset)
    for key, offset in CALLS.items():
        result[key] = hex(guard + offset)
    result.update(planet_registry_global=hex(gnames['G11']), null_planet_global=hex(gnames['G12']),
                  job_registry_global=hex(gnames['G13']), null_job_global=hex(gnames['G14']),
                  resource_database_global=hex(gnames['G2']), profiler_flag_global=hex(vnames['G12']),
                  define_global=hex(stores[0]))
    return result


def strip_notes(section):
    return {k: v for k, v in (section or {}).items() if k != 'note'}


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--exe', required=True)
    parser.add_argument('--manifest', required=True, type=Path)
    parser.add_argument('--write', action='store_true', help='write the manifest section')
    parser.add_argument('--fixture', type=Path, help='write job_values.bin into this folder')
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
        # job_values.bin: b'SMTJOB01'; the routine count; per routine (guard, job_value, table_init, reduced_slots): rva,
        # size, bytes, its function table entry (begin, end, unwind rva), the unwind data's size and bytes, the external
        # count, then per external its kind (0 call, 1 jump, 2 rip, 3 gs), offset and target. The three callees are
        # carried for their hash checks only (the test runs models over them), so their externals are not listed.
        kinds = dict(call=0, jump=1, rip=2, gs=3)
        data = bytearray(b'SMTJOB01')
        blocks = [found['guard']] + [dict(found[k], externals=[]) for k in ('job_value', 'table_init', 'reduced_slots')]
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
        (args.fixture / 'job_values.bin').write_bytes(bytes(data))
        (args.fixture / 'job_values_fixture.json').write_text(json.dumps(
            dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                 fixture='job_values.bin', sha256=hashlib.sha256(data).hexdigest(), routines=len(blocks)),
            indent=2) + '\n', encoding='utf-8', newline='\n')
        print(f'Wrote job_values.bin with {len(blocks)} routines; game was not launched')
    print(f'{SECTION}: guard {found["guard"]["rva"]} ({found["guard"]["size"]} bytes), job routine '
          f'{found["job_value"]["rva"]}, constructor {found["table_init"]["rva"]}, reduced slots '
          f'{found["reduced_slots"]["rva"]}, calls {found["lower_call"]} {found["raise_call"]}, profiler flag '
          f'{found["profiler_flag_global"]}')


if __name__ == '__main__':
    main()
