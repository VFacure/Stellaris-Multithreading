"""Find, check and record the engine's two modifier value lookups for feature modifier_scan, and extract the test
fixture. Static only; never runs the game.

    python tools/modifier_scan.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json [--write]
    python tools/modifier_scan.py --exe <stellaris.exe> --manifest <manifest.json> --fixture research/private/<id>

Every object that carries modifiers (ships, fleets, planets, pops, countries) keeps them in a container: an array of
32-bit modifier ids, its count, and an array of 16-byte entries whose first quad word is the value. Two leaf routines
answer "the value of modifier id N" by walking the id array one id per step until it matches:

- `general` (4.6.0 0x2d3750): (container, out, id). The value of the first slot holding the id, or 0. When the
  modifier type's entry (a table of 0xb0-byte entries behind the global `type_table`) has flag bit 5 set, a negative
  value reads as 0 and a value above 100,000 as 100,000.
- `paired` (4.6.0 0xe40d40): (owner, out, container, id). The same value for the id, plus the same value for the id
  the routine `map` (owner, id) gives, scanned again. `map` is called exactly once.

The feature answers the same questions with the same reads, four ids per step (src/modifier_scan.hpp).

This tool:
- finds each routine on the build: first at the manifest's RVA if it has one, else by the reviewed bytes with every
  external displacement masked (exactly one match in the executable, inside an unwind range of the same size);
- requires its instruction listing to equal the reviewed 4.6.0 listing below, with external targets set aside. So
  every field the hook relies on (the offsets, the 16-byte stride, the type table's stride, flag offset and bit, the
  cap, the single map call and the order of the scans) is the instructions' own, not inferred;
- reads the two externals the hook uses: the type table global and the map routine;
- with --write, records the `modifier_scan` section; with --fixture, writes modifier_scan.bin for the test.

Exit code 0 when every fact holds.
"""
import argparse
import hashlib
import json
import re
import struct
from pathlib import Path

from binary_query import Binary
from code_patches import external_records
from extract_test_kernels import externals

ROUTINES = ('general', 'paired')
# The layout both routines read, as their reviewed instructions spell it.
LAYOUT = dict(container_ids=0x10, container_count=0x1c, container_values=0x38, value_stride=16,
              type_stride=0xb0, type_flags=0xa8, capped_bit=5, cap=100000)

# The reviewed listings (4.6.0), one instruction per line. `T` stands for an external target: a RIP-relative global
# or a call's destination. Internal branch targets are written as offsets from the routine's start (`+0x..`).
REFERENCE = {
    'general': '''
mov qword ptr [rsp + 8], rbx
xor eax, eax
mov r11, rdx
mov edx, dword ptr [rcx + 0x1c]
mov r9d, eax
test edx, edx
jle +0x8f
mov rbx, qword ptr [rcx + 0x10]
nop dword ptr [rax + rax]
movsxd r10, r9d
cmp dword ptr [rbx + r10*4], r8d
je +0x3d
inc r9d
cmp r9d, edx
jl +0x20
mov qword ptr [r11], rax
mov rax, r11
mov rbx, qword ptr [rsp + 8]
ret
mov r9, qword ptr [rcx + 0x38]
add r10, r10
movsxd rcx, r8d
imul rdx, rcx, 0xb0
mov rcx, qword ptr [rip + T]
mov r8d, dword ptr [rdx + rcx + 0xa8]
shr r8d, 5
test r8b, 1
je +0x8b
mov rcx, qword ptr [r9 + r10*8]
test rcx, rcx
js +0x8f
mov edx, 0x186a0
mov rax, rcx
cmp rcx, rdx
cmovg rax, rdx
mov qword ptr [r11], rax
mov rax, r11
mov rbx, qword ptr [rsp + 8]
ret
mov rax, qword ptr [r9 + r10*8]
mov rbx, qword ptr [rsp + 8]
mov qword ptr [r11], rax
mov rax, r11
ret''',
    'paired': '''
mov qword ptr [rsp + 8], rbx
mov qword ptr [rsp + 0x10], rbp
mov qword ptr [rsp + 0x18], rsi
mov qword ptr [rsp + 0x20], rdi
push r12
push r14
push r15
sub rsp, 0x20
mov esi, dword ptr [r8 + 0x1c]
xor ebx, ebx
mov r15, qword ptr [rip + T]
mov rbp, r8
mov r14, rdx
mov r10, rcx
mov eax, ebx
mov r12d, 0x186a0
test esi, esi
jle +0x53
mov rdx, qword ptr [r8 + 0x10]
movsxd rcx, eax
cmp dword ptr [rdx + rcx*4], r9d
je +0x85
inc eax
cmp eax, esi
jl +0x44
mov edx, r9d
mov rcx, r10
call T
mov edx, eax
mov rdi, rbx
test esi, esi
jle +0x10f
mov r8, qword ptr [rbp + 0x10]
mov eax, ebx
movsxd rcx, eax
cmp dword ptr [r8 + rcx*4], edx
je +0xd6
inc eax
cmp eax, esi
jl +0x71
jmp +0x10f
mov rdi, qword ptr [r8 + 0x38]
add rcx, rcx
movsxd rax, r9d
mov rdi, qword ptr [rdi + rcx*8]
imul rcx, rax, 0xb0
mov eax, dword ptr [rcx + r15 + 0xa8]
shr eax, 5
test al, 1
je +0xc7
test rdi, rdi
jns +0xc0
mov edx, r9d
mov rcx, r10
mov rdi, rbx
call T
mov edx, eax
jmp +0x6b
cmp rdi, r12
cmovg rdi, r12
mov edx, r9d
mov rcx, r10
call T
mov edx, eax
jmp +0x6b
mov rax, qword ptr [rbp + 0x38]
add rcx, rcx
mov rax, qword ptr [rax + rcx*8]
movsxd rcx, edx
imul rdx, rcx, 0xb0
mov ecx, dword ptr [rdx + r15 + 0xa8]
shr ecx, 5
test cl, 1
je +0x10c
test rax, rax
js +0x10f
cmp rax, r12
mov rbx, rax
cmovg rbx, r12
jmp +0x10f
mov rbx, rax
mov rbp, qword ptr [rsp + 0x48]
lea rax, [rbx + rdi]
mov rbx, qword ptr [rsp + 0x40]
mov rsi, qword ptr [rsp + 0x50]
mov rdi, qword ptr [rsp + 0x58]
mov qword ptr [r14], rax
mov rax, r14
add rsp, 0x20
pop r15
pop r14
pop r12
ret''',
}
# The externals each routine must have, in order: the type table global, then (paired) the map routine three times.
EXPECTED_KINDS = {'general': ['rip'], 'paired': ['rip', 'call', 'call', 'call']}
# Where to look on a build whose manifest has no section yet: the reviewed 4.6.0 sites.
REFERENCE_RVA = {'general': 0x2d3750, 'paired': 0xe40d40}


def fail(message):
    raise SystemExit(f'modifier_scan: {message}')


def normalized(binary, code, rva):
    """The routine's listing with external targets written `T` and internal branch targets as offsets."""
    lines, end = [], rva + len(code)
    for ins in binary.cs.disasm(code, rva):
        text = f'{ins.mnemonic} {ins.op_str}'.strip()
        text = re.sub(r'\[rip \+ 0x[0-9a-f]+\]', '[rip + T]', text)
        if ins.mnemonic == 'call' or ins.mnemonic.startswith('j'):
            m = re.fullmatch(r'(\w+) (0x[0-9a-f]+)', text)
            if m:
                target = int(m.group(2), 16)
                text = f'{m.group(1)} +{target - rva:#x}' if rva <= target < end else f'{m.group(1)} T'
        lines.append(text)
    return lines


def routine_record(binary, rva, size):
    code = binary.read(rva, size)
    return dict(rva=f'{rva:#x}', size=size, sha256=hashlib.sha256(code).hexdigest(),
                externals=[dict(kind=k, offset=f'{o:#x}', target=f'{t:#x}') for k, o, t in externals(binary, code, rva)])


def check_routine(binary, name, rva):
    reference = REFERENCE[name].strip().splitlines()
    span = binary.enclosing(rva)
    if not span or span[0] != rva:
        fail(f'{name}: {rva:#x} does not start an unwind range')
    size = span[1] - span[0]
    code = binary.read(rva, size)
    if normalized(binary, code, rva) != reference:
        fail(f'{name}: the listing at {rva:#x} differs from the reviewed one')
    found = externals(binary, code, rva)
    if [k for k, _, _ in found] != EXPECTED_KINDS[name]:
        fail(f'{name}: unexpected external references {found}')
    if name == 'paired' and len({t for k, _, t in found if k == 'call'}) != 1:
        fail('paired: the three calls do not all reach one map routine')
    return rva, size, code, found


def locate(binary, name, section):
    """The routine's RVA on this build: the manifest's when present, else the reviewed site, else a byte search."""
    if section and name in section:
        return int(section[name]['rva'], 16)
    rva = REFERENCE_RVA[name]
    span = binary.enclosing(rva)
    if span and span[0] == rva:
        try:
            check_routine(binary, name, rva)
            return rva
        except SystemExit:
            pass
    return search(binary, name)


def search(binary, name):
    """Find the routine by its listing: scan unwind ranges of the reference's size and compare listings."""
    reference = REFERENCE[name].strip().splitlines()
    size = {'general': 155, 'paired': 312}[name]
    hits = []
    for start, end in binary.functions:
        if end - start != size:
            continue
        code = binary.read(start, size)
        if normalized(binary, code, start) == reference:
            hits.append(start)
    if len(hits) != 1:
        fail(f'{name}: {len(hits)} routines match the reviewed listing')
    return hits[0]


def verify(binary, manifest):
    section = manifest.get('modifier_scan')
    facts, records = [], {}
    for name in ROUTINES:
        rva = locate(binary, name, section)
        rva, size, code, found = check_routine(binary, name, rva)
        record = routine_record(binary, rva, size)
        if section and name in section and section[name] != record:
            fail(f'{name}: the manifest record differs from the executable')
        records[name] = record
        facts.append(f'{name}: {rva:#x}, {size} bytes, the reviewed listing; externals {[(k, hex(t)) for k, _, t in found]}')
    general_table = int(records['general']['externals'][0]['target'], 16)
    paired_table = int(records['paired']['externals'][0]['target'], 16)
    if general_table != paired_table:
        fail('the two routines read different type table globals')
    map_rva = int(records['paired']['externals'][1]['target'], 16)
    if section:
        if int(section['type_table'], 16) != general_table or int(section['map'], 16) != map_rva:
            fail('the manifest\'s type table or map routine differs from the instructions')
        for key, value in LAYOUT.items():
            if section.get(key) != value:
                fail(f'the manifest\'s {key} differs from the reviewed listing')
    facts.append(f'type table global {general_table:#x} (entries {LAYOUT["type_stride"]:#x}, flags at '
                 f'{LAYOUT["type_flags"]:#x}, bit {LAYOUT["capped_bit"]}); map routine {map_rva:#x}; container ids '
                 f'{LAYOUT["container_ids"]:#x}, count {LAYOUT["container_count"]:#x}, values {LAYOUT["container_values"]:#x} '
                 f'(16-byte entries); cap {LAYOUT["cap"]}')
    built = dict(note='The two modifier value lookups (tools/modifier_scan.py): each walks a container\'s 32-bit id '
                      'array one id per step; the paired one adds the value of the id the map routine gives.',
                 general=records['general'], paired=records['paired'], type_table=f'{general_table:#x}',
                 map=f'{map_rva:#x}', **LAYOUT)
    return facts, built


def fixture(binary, manifest, output):
    """modifier_scan.bin: b'SMTMOD01', a routine count, then per routine (ROUTINES order): rva, size, external count,
    the bytes, and (kind, offset, displacement offset, target) per external."""
    section = manifest['modifier_scan']
    data = bytearray(b'SMTMOD01' + struct.pack('<I', len(ROUTINES)))
    for name in ROUTINES:
        rva, size, code, _ = check_routine(binary, name, int(section[name]['rva'], 16))
        records = external_records(binary, code, rva)
        data += struct.pack('<QII', rva, len(code), len(records)) + code
        for kind, offset, disp, target in records:
            data += struct.pack('<IIIQ', kind, offset, disp, target)
    output.mkdir(parents=True, exist_ok=True)
    (output / 'modifier_scan.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='modifier_scan.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'modifier_scan_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print('Wrote modifier_scan.bin; game was not launched')


def write_manifest(path, built):
    raw = path.read_bytes().decode('utf-8')
    crlf = '\r\n' in raw
    manifest = json.loads(raw.replace('\r\n', '\n'))
    manifest['modifier_scan'] = built
    text = json.dumps(manifest, indent=2, ensure_ascii=True) + '\n'
    path.write_bytes((text.replace('\n', '\r\n') if crlf else text).encode('utf-8'))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', required=True)
    parser.add_argument('--manifest', type=Path, required=True)
    parser.add_argument('--fixture', type=Path)
    parser.add_argument('--output', type=Path)
    parser.add_argument('--write', action='store_true')
    args = parser.parse_args()
    manifest = json.loads(args.manifest.read_text(encoding='utf-8'))
    try:
        binary = Binary(args.exe, expected_sha256=manifest['executable']['sha256'])
    except ValueError as error:
        raise SystemExit(str(error))
    if args.fixture:
        fixture(binary, manifest, args.fixture)
        return
    if args.write:
        manifest.pop('modifier_scan', None)
    facts, built = verify(binary, manifest)
    if args.write:
        write_manifest(args.manifest, built)
        facts.append('section written')
    if args.output:
        report = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                      status='passed', facts=facts)
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    for fact in facts:
        print(fact)
    print(f'modifier_scan: {len(facts)} facts hold on {manifest["build_id"]}; game was not launched')


if __name__ == '__main__':
    main()
