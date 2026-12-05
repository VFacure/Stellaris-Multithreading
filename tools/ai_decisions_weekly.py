"""The AI decision planner, its country getter and its one call site, proven from the instructions for the feature
ai_decisions_weekly (second mask word). Static only; the game is never launched.

    python tools/ai_decisions_weekly.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json
    python tools/ai_decisions_weekly.py ... --write                  writes the manifest section
    python tools/ai_decisions_weekly.py ... --fixture research/private/<id>   writes ai_decisions_weekly.bin

What the engine does (4.6.1):

- The decision scorer is the one routine that names both "decision." and ".ai_weight": for one planet (or sector) it
  weighs every decision (ai_weight, which asks allowed, which asks potential) and keeps the best so far.
- The decision planner is the one routine that calls the scorer (twice: once per planet when the empire has no sectors,
  once per planet of each sector otherwise). It then checks that the best decision is affordable and valid, and posts
  the command to enact it: at most one decision per run.
- The planner is called from exactly one call instruction, in the interior minister's update; nothing else jumps to
  it or holds its address. The minister reads nothing the planner returns.
- The planner's first call is the minister's country getter, with the planner's own argument. The getter reads the
  minister's AI object (+8), asks its virtual for the AI core, reads the country id there, looks it up in the country
  registry the weekly AI layout names (index, count, entries, entry stride and object, full id), falls back to a
  placeholder object, and tail-calls the country's virtual that returns the object itself.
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

SECTION = 'ai_decisions_weekly'
NOTE = ('Feature ai_decisions_weekly. Checked by tools/ai_decisions_weekly.py; see research/Script Time on '
        'BENCH_2368.md.')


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
    """Every RVA where `text` starts and runs to a NUL, in any section. The linker merges a string into the tail of a
    longer one, so the byte before it need not be a NUL."""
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


# RIP-relative forms that take a string's address or its first bytes: lea and mov of a 64-bit register, and the 8- and
# 16-byte loads the compiler uses to copy a short literal (movsd, movups). Each is (opcode bytes, ModRM index).
RIP_FORMS = ((b'\x48\x8d', 2), (b'\x4c\x8d', 2), (b'\x48\x8b', 2), (b'\x4c\x8b', 2), (b'\xf2\x0f\x10', 3),
             (b'\xf2\x44\x0f\x10', 4), (b'\x0f\x10', 2), (b'\x44\x0f\x10', 3))


def rip_users(binary, text_rva, text, targets):
    """Routines holding a RIP-relative lea or load (RIP_FORMS) of one of `targets`, checked by decoding."""
    users = set()
    for opcode, modrm in RIP_FORMS:
        pattern = opcode + b'\0' * 5
        for h in find_all(text_rva, text, pattern, [True] * len(opcode) + [False] * 5):
            if binary.read(h + modrm, 1)[0] & 0xc7 != 0x05 or rel32(binary, h + modrm + 1) not in targets:
                continue
            ins = next(binary.cs.disasm(binary.read(h, 16), h), None)
            span = binary.enclosing(h)
            if ins is None or not span or ins.size != modrm + 5:
                continue
            starts = {i.address for i in binary.cs.disasm(binary.read(span[0], span[1] - span[0]), span[0])}
            if h in starts:
                users.add(span[0])
    return users


def instructions(binary, rva):
    start, size = routine_of(binary, rva)
    return list(binary.cs.disasm(binary.read(start, size), start))


def direct_branches(binary, text_rva, text, target):
    calls = [h for h in find_all(text_rva, text, b'\xe8\0\0\0\0', [True, False, False, False, False]) if rel32(binary, h + 1) == target]
    jumps = [h for h in find_all(text_rva, text, b'\xe9\0\0\0\0', [True, False, False, False, False]) if rel32(binary, h + 1) == target]
    whole = []
    for h in calls:
        span = binary.enclosing(h)
        starts = {i.address for i in binary.cs.disasm(binary.read(span[0], span[1] - span[0]), span[0])} if span else set()
        if h in starts:
            whole.append(h)
    return whole, jumps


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


def expect(ops, pattern, what):
    """The next instruction matching `pattern` (a regex on 'mnemonic op_str'); its match. Consumes the list."""
    while ops:
        ins = ops.pop(0)
        m = re.fullmatch(pattern, f'{ins.mnemonic} {ins.op_str}'.strip())
        if m:
            return ins, m
    raise SystemExit(f'country getter: {what} not found in order')


def discover(binary, manifest):
    text_rva, text = text_section(binary)
    weekly = manifest['weekly_ai']
    num = lambda v: int(v, 0)  # capstone prints a displacement under 10 in decimal
    scorers = rip_users(binary, text_rva, text, string_rvas(binary, 'decision.')) & \
        rip_users(binary, text_rva, text, string_rvas(binary, '.ai_weight'))
    if len(scorers) != 1:
        raise SystemExit(f'scorer: {len(scorers)} routines name both "decision." and ".ai_weight" (expected 1)')
    scorer = scorers.pop()
    calls, jumps = direct_branches(binary, text_rva, text, scorer)
    planners = {binary.enclosing(c)[0] for c in calls}
    if len(calls) != 2 or jumps or len(planners) != 1:
        raise SystemExit(f'planner: the scorer has {len(calls)} calls in {len(planners)} routines and {len(jumps)} jumps '
                         '(expected 2 calls in one routine, no jump)')
    planner = planners.pop()
    calls, jumps = direct_branches(binary, text_rva, text, planner)
    if len(calls) != 1 or jumps or pointers_to(binary, planner):
        raise SystemExit(f'planner: {len(calls)} calls, {len(jumps)} jumps, {len(pointers_to(binary, planner))} pointers '
                         '(expected exactly one call and nothing else)')
    site = calls[0]
    caller = binary.enclosing(site)[0]
    # The minister reads nothing the planner returns: the next instruction does not read rax or any part of it.
    after = next(binary.cs.disasm(binary.read(site + 5, 16), site + 5))
    read, written = after.regs_access()
    names = {after.reg_name(r) for r in read}
    if names & {'rax', 'eax', 'ax', 'al', 'ah'}:
        raise SystemExit(f'call site: the instruction after the call reads the planner result ({after.mnemonic} {after.op_str})')
    # The planner's first call is the getter, with the planner's own rcx: nothing before it writes rcx.
    body = instructions(binary, planner)
    first = next(i for i in body if i.mnemonic == 'call')
    for ins in body[:body.index(first)]:
        _, wrote = ins.regs_access()
        if {ins.reg_name(r) for r in wrote} & {'rcx', 'ecx', 'cx', 'cl'}:
            raise SystemExit(f'planner: rcx is written before the first call ({ins.mnemonic} {ins.op_str})')
    if first.operands[0].type != 2:  # an immediate target
        raise SystemExit('planner: the first call is not direct')
    getter = first.operands[0].imm
    # The getter's instructions, in order, with the weekly AI layout's registry facts.
    ops = instructions(binary, getter)
    _, m = expect(ops, r'mov rcx, qword ptr \[rcx \+ (0x[0-9a-f]+|[0-9]+)\]', 'the AI object load')
    minister_ai_offset = hex(num(m.group(1)))
    expect(ops, r'mov rax, qword ptr \[rcx\]', 'the AI object vtable')
    _, m = expect(ops, r'call qword ptr \[rax \+ (0x[0-9a-f]+|[0-9]+)\]', 'the AI core virtual')
    ai_core_slot = hex(num(m.group(1)))
    ins, _ = expect(ops, r'mov r8, qword ptr \[rip \+ 0x[0-9a-f]+\]', 'the registry load')
    if ins.address + ins.size + ins.operands[1].mem.disp != num(weekly['country_registry_global_rva']):
        raise SystemExit('country getter: not the weekly AI layout country registry')
    _, m = expect(ops, r'mov edx, dword ptr \[rax \+ (0x[0-9a-f]+|[0-9]+)\]', 'the country id load')
    if num(m.group(1)) != num(weekly['ai_country_offset']):
        raise SystemExit('country getter: the AI core country id is not the weekly AI layout ai_country_offset')
    _, m = expect(ops, r'cmp eax, dword ptr \[r8 \+ (0x[0-9a-f]+|[0-9]+)\]', 'the registry count test')
    if num(m.group(1)) != num(weekly['registry_count_offset']):
        raise SystemExit('country getter: registry count offset differs')
    _, m = expect(ops, r'mov rax, qword ptr \[r8 \+ (0x[0-9a-f]+|[0-9]+)\]', 'the registry entries load')
    if num(m.group(1)) != num(weekly['registry_entries_offset']):
        raise SystemExit('country getter: registry entries offset differs')
    expect(ops, r'add rcx, rcx', 'the entry stride (16 bytes: doubled index, scaled by 8)')
    _, m = expect(ops, r'mov rcx, qword ptr \[rax \+ rcx\*8 \+ (0x[0-9a-f]+|[0-9]+)\]', 'the entry object load')
    if weekly['registry_entry_stride'] != 16 or num(m.group(1)) != num(weekly['registry_entry_object_offset']):
        raise SystemExit('country getter: registry entry stride or object offset differs')
    _, m = expect(ops, r'cmp dword ptr \[rcx \+ (0x[0-9a-f]+|[0-9]+)\], edx', 'the full id test')
    if num(m.group(1)) != num(weekly['country_id_offset']):
        raise SystemExit('country getter: the id test is not the weekly AI layout country_id_offset')
    ins, _ = expect(ops, r'mov rcx, qword ptr \[rip \+ 0x[0-9a-f]+\]', 'the placeholder load')
    placeholder = ins.address + ins.size + ins.operands[1].mem.disp
    expect(ops, r'mov rax, qword ptr \[rcx\]', 'the country vtable')
    _, m = expect(ops, r'jmp qword ptr \[rax \+ (0x[0-9a-f]+|[0-9]+)\]', 'the country virtual tail call')
    country_slot = num(m.group(1))
    if ops:
        raise SystemExit('country getter: instructions after the tail call')
    # That virtual returns the country object itself (mov rax, rcx; ret) in the reviewed country vtable.
    vtable = num(manifest['country_write_watch']['country_vtable_rva'])
    self_rva = struct.unpack('<Q', binary.read(vtable + country_slot, 8))[0] - binary.pe.OPTIONAL_HEADER.ImageBase
    if binary.read(self_rva, 4) != bytes.fromhex('488bc1c3'):
        raise SystemExit('country getter: the country virtual does not return the object itself')
    return dict(planner=routine_record(binary, planner), country_of=routine_record(binary, getter),
                call_site=hex(site), caller=routine_record(binary, caller), scorer=hex(scorer),
                minister_ai_offset=minister_ai_offset, ai_core_slot=ai_core_slot, placeholder_global=hex(placeholder),
                country_slot=hex(country_slot),
                country_self=dict(rva=hex(self_rva), size=4, sha256=hashlib.sha256(binary.read(self_rva, 4)).hexdigest(),
                                  externals=[]))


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
    parser.add_argument('--fixture', type=Path, help='write ai_decisions_weekly.bin into this folder')
    args = parser.parse_args()
    manifest = json.loads(args.manifest.read_text(encoding='utf-8'))
    try:
        binary = Binary(args.exe, expected_sha256=manifest['executable']['sha256'])
    except ValueError as error:
        raise SystemExit(str(error))
    found = discover(binary, manifest)
    if args.write:
        manifest[SECTION] = dict(note=NOTE, **found)
        # Keep the file's own line endings (some manifests are CRLF), so only the section changes.
        ending = '\r\n' if b'\r\n' in args.manifest.read_bytes()[:4096] else '\n'
        args.manifest.write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8', newline=ending)
        print(f'{SECTION}: wrote the section into {args.manifest}')
    elif strip_notes(manifest.get(SECTION)) != found:
        raise SystemExit(f'{SECTION}: the manifest differs from the instructions')
    if args.fixture:
        # The test's routines at their RVAs: the getter and the country virtual it reaches run; the planner and its
        # caller are checked by hash and by the call instruction.
        data = bytearray(b'SMTADW01')
        blocks = [found['planner'], found['country_of'], found['caller'], found['country_self']]
        data += struct.pack('<I', len(blocks))
        for b in blocks:
            rva, size = int(b['rva'], 16), b['size']
            data += struct.pack('<II', rva, size) + binary.read(rva, size)
        args.fixture.mkdir(parents=True, exist_ok=True)
        (args.fixture / 'ai_decisions_weekly.bin').write_bytes(bytes(data))
        (args.fixture / 'ai_decisions_weekly_fixture.json').write_text(json.dumps(
            dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                 fixture='ai_decisions_weekly.bin', sha256=hashlib.sha256(data).hexdigest(), routines=len(blocks)),
            indent=2) + '\n', encoding='utf-8', newline='\n')
        print(f'Wrote ai_decisions_weekly.bin with {len(blocks)} routines; game was not launched')
    print(f'{SECTION}: planner {found["planner"]["rva"]} ({found["planner"]["size"]} bytes), getter {found["country_of"]["rva"]}, '
          f'one call at {found["call_site"]} in {found["caller"]["rva"]}, scorer {found["scorer"]}')


if __name__ == '__main__':
    main()
