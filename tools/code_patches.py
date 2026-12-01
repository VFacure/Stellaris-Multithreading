"""Discovery report and test fixture for the reviewed in-place code patches (features fleet_parallel_grain and
combat_no_copy). Static only; the game is never launched.

    python tools/code_patches.py --exe <stellaris.exe> --expected-sha256 <hash> --output <report.json>
    python tools/code_patches.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json
                                 --output research/private/<id>

The first form finds each patch site by a structural rule and writes a report to copy into the manifest.
The second writes the private fixture code_patches.bin from the reviewed manifest only: each routine must match its
reviewed hash and external references, and each site must hold the reviewed original bytes.

The rules, both adopted from stellaris-perf by Yidhar (MIT, https://github.com/Yidhar/stellaris-perf) and checked
again here on the executable:

- fleet_parallel_grain: the routine that logs "UpdateShipParallel, created %d random values" computes the chunk of its
  parallel-for as max(1, count / tasks / 3): `mov eax, 1 ; cmp edx, eax ; cmovg eax, edx`, right after the
  divide-by-three multiply (0x55555556). Five NOPs over `cmp ; cmovg` leave the chunk at 1: one item per claim.
- combat_no_copy: the ship range body that CShipUpdateParallelFunc runs looks up each ship's fleet in the combat
  participants table; for a fleet with an entry it deep-copies the entry's SCombatParticipants (seven arrays) onto
  the stack, passes the copy to CShip::MicroUpdateParallel as a const reference, and destroys it. The patch replaces
  the start of the copy with `lea r8, [rbx+10h] ; xor ebx, ebx ; jmp join`: the callee gets the table's own object, and
  bit 0 of r14d (destroy the copy) stays clear, so no destructor runs.
"""
import argparse
import hashlib
import json
import re
import struct
from pathlib import Path

import capstone

from binary_query import Binary
from extract_test_kernels import externals
from fleet_kernels import kernel_size

KINDS = ('call', 'jump', 'rip', 'gs')
FEATURE_BITS = dict(fleet_parallel_grain=4096, combat_no_copy=8192)


def text_section(binary):
    section = next(s for s in binary.pe.sections if s.Name.startswith(b'.text'))
    start = section.PointerToRawData
    return section.VirtualAddress, binary.data[start:start + section.Misc_VirtualSize]


def find_all(text_rva, text, pattern, mask=None):
    regex = re.compile(b''.join(re.escape(bytes([b])) if (mask is None or mask[i]) else b'.'
                                for i, b in enumerate(pattern)), re.S)
    return [text_rva + m.start() for m in regex.finditer(text)]


def string_rva(binary, text):
    """The RVA of a NUL-terminated string in .rdata."""
    raw = text.encode() + b'\0'
    for section in binary.pe.sections:
        data = binary.data[section.PointerToRawData:section.PointerToRawData + section.SizeOfRawData]
        index = data.find(raw)
        if index >= 0 and (index == 0 or data[index - 1] == 0):
            return section.VirtualAddress + index
    raise SystemExit(f'string not found: {text!r}')


def routine_of(binary, rva, trim_tables=False):
    span = binary.enclosing(rva)
    if not span:
        raise SystemExit(f'{rva:#x}: not inside an unwind-described routine')
    start = span[0]
    # A routine's unwind entries may chain; walk back to the first entry of the run.
    return start, kernel_size(binary, start, trim_tables)


def grain_site(binary, text_rva, text):
    log = string_rva(binary, 'UpdateShipParallel, created %d random values, last one is %d')
    users = [r for r, _, t in rip_users(binary, text_rva, text, log)]
    routines = {routine_of(binary, r) for r in users}
    if len(routines) != 1:
        raise SystemExit(f'fleet_parallel_grain: the log string is used by {len(routines)} routines')
    start, size = routines.pop()
    code = binary.read(start, size)
    clamp = bytes.fromhex('b8010000003bd00f4fc2')  # mov eax, 1 ; cmp edx, eax ; cmovg eax, edx
    hits = [i for i in range(len(code)) if code.startswith(clamp, i)]
    hits = [i for i in hits if bytes.fromhex('56555555') in code[max(0, i - 24):i]]
    if len(hits) != 1:
        raise SystemExit(f'fleet_parallel_grain: {len(hits)} divide-by-three clamps in the routine (expected 1)')
    site = start + hits[0] + 5
    return dict(name='fleet_parallel_grain1', feature='fleet_parallel_grain', routine_rva=start, routine_size=size,
                site=site, original=binary.read(site, 5), patched=b'\x90' * 5)


def rip_users(binary, text_rva, text, target):
    """(instruction rva, kind, target) for instructions whose RIP-relative operand is target."""
    import numpy as np
    raw = np.frombuffer(text, dtype=np.uint8)
    n = len(raw) - 4
    disp = (raw[:n].astype(np.int64) | raw[1:n + 1].astype(np.int64) << 8 | raw[2:n + 2].astype(np.int64) << 16 |
            raw[3:n + 3].astype(np.int64) << 24)
    disp = np.where(disp >= 2**31, disp - 2**32, disp)
    out = []
    for i in np.nonzero(text_rva + np.arange(n) + 4 + disp == target)[0]:
        for back in (3, 2, 4):
            start = text_rva + int(i) - back
            ins = next(binary.cs.disasm(binary.read(start, 16), start), None)
            if ins and ins.address + ins.size == text_rva + int(i) + 4 and any(
                    o.type == capstone.CS_OP_MEM and o.mem.base == capstone.x86.X86_REG_RIP for o in ins.operands):
                out.append((start, 'rip', target))
                break
    return out


def combat_site(binary, text_rva, text):
    head = bytes([0x80, 0x7B, 0x04, 0xFF, 0x0F, 0x84, 0, 0, 0, 0, 0x48, 0x8D, 0x05, 0, 0, 0, 0, 0x48, 0x89, 0x45, 0xD0,
                  0x33, 0xC0, 0x48, 0x89, 0x45, 0xD8, 0x48, 0x89, 0x45, 0xE0, 0x44, 0x8B, 0x4B, 0x24, 0x4C, 0x8B, 0x43,
                  0x18, 0x33, 0xD2, 0x48, 0x8D, 0x4D, 0xD0, 0xE8])
    mask = [1] * 6 + [0] * 4 + [1] * 3 + [0] * 4 + [1] * 29
    hits = find_all(text_rva, text, head, mask)
    if len(hits) != 1:
        raise SystemExit(f'combat_no_copy: the SCombatParticipants copy was found {len(hits)} times (expected 1)')
    site = hits[0] + 10
    start, size = routine_of(binary, site)
    tail = bytes.fromhex('4c8d45d04183ce0133dbe9')  # lea r8,[rbp-30h]; or r14d,1; xor ebx,ebx; jmp join
    window = binary.read(site, 0x300)
    tails = [i for i in range(len(window)) if window.startswith(tail, i)]
    if len(tails) != 1:
        raise SystemExit(f'combat_no_copy: the end of the copy was found {len(tails)} times (expected 1)')
    jump_end = site + tails[0] + len(tail) + 4
    join = jump_end + struct.unpack('<i', window[tails[0] + len(tail):tails[0] + len(tail) + 4])[0]
    if binary.read(join, 7) != bytes.fromhex('4489b5b8000000'):
        raise SystemExit('combat_no_copy: the join point is not `mov [rbp+0B8h], r14d`')
    if not (start <= join < start + size):
        raise SystemExit('combat_no_copy: the join point is outside the routine')
    patched = bytes.fromhex('4c8d431033db') + b'\xe9' + struct.pack('<i', join - (site + 11))
    return dict(name='combat_no_copy', feature='combat_no_copy', routine_rva=start, routine_size=size, site=site,
                original=binary.read(site, 11), patched=patched)


def external_records(binary, code, rva):
    """(kind, instruction offset, displacement offset, target): where the harness rewrites each reference."""
    records = []
    reviewed = externals(binary, code, rva)
    index = 0
    for ins in binary.cs.disasm(code, rva):
        while index < len(reviewed) and reviewed[index][1] == ins.address - rva:
            kind, offset, target = reviewed[index]
            if kind in ('call', 'jump'):
                if ins.size != 5 and not (ins.size == 6 and ins.bytes[0] == 0x0f):
                    raise SystemExit(f'{rva + offset:#x}: only rel32 branches leave a routine')
                disp = offset + ins.size - 4
            elif kind == 'rip':
                disp = offset + ins.disp_offset
            else:
                disp = offset + ins.disp_offset
            records.append((KINDS.index(kind), offset, disp, target))
            index += 1
    if index != len(reviewed):
        raise SystemExit(f'{rva:#x}: external references out of order')
    return records


def fixture(binary, manifest_path, output):
    """code_patches.bin: b'SMTPAT01', count; per patch: feature, routine size, site offset, length, original[16],
    patched[16], external count, the routine bytes, then (kind, offset, displacement offset, target) per external."""
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    # Only this tool's features: other features' patches (tools/ai_code_patches.py) have fixtures of their own.
    patches = [p for p in manifest['code_patches'] if p['feature'] in FEATURE_BITS]
    data = bytearray(b'SMTPAT01' + struct.pack('<I', len(patches)))
    for patch in patches:
        routine = patch['routine']
        rva, size = int(routine['rva'], 16), routine['size']
        code = binary.read(rva, size)
        if len(code) != size or hashlib.sha256(code).hexdigest() != routine['sha256']:
            raise SystemExit(f'{patch["name"]}: routine bytes differ from the reviewed manifest')
        reviewed = [(e['kind'], int(e['offset'], 16), int(e['target'], 16)) for e in routine['externals']]
        if externals(binary, code, rva) != reviewed:
            raise SystemExit(f'{patch["name"]}: external references differ from the manifest')
        site = int(patch['site'], 16)
        original, patched = bytes.fromhex(patch['original']), bytes.fromhex(patch['patched'])
        if binary.read(site, len(original)) != original:
            raise SystemExit(f'{patch["name"]}: the site does not hold the reviewed original bytes')
        records = external_records(binary, code, rva)
        data += struct.pack('<IIII', FEATURE_BITS[patch['feature']], size, site - rva, len(original))
        data += original.ljust(16, b'\0') + patched.ljust(16, b'\0') + struct.pack('<I', len(records)) + code
        for kind, offset, disp, target in records:
            data += struct.pack('<IIIQ', kind, offset, disp, target)
    output.mkdir(parents=True, exist_ok=True)
    (output / 'code_patches.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='code_patches.bin', sha256=hashlib.sha256(data).hexdigest(), patches=len(patches))
    (output / 'code_patches_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'Wrote code_patches.bin with {len(patches)} patches; game was not launched')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', required=True)
    parser.add_argument('--expected-sha256')
    parser.add_argument('--fixture', type=Path, help='reviewed manifest; write the test fixture instead of a report')
    parser.add_argument('--output', required=True, type=Path)
    args = parser.parse_args()
    expected = args.expected_sha256
    if args.fixture:
        expected = json.loads(args.fixture.read_text(encoding='utf-8'))['executable']['sha256']
    if not expected:
        parser.error('supply --expected-sha256 or --fixture')
    try:
        binary = Binary(args.exe, expected_sha256=expected)
    except ValueError as error:
        raise SystemExit(str(error))
    if args.fixture:
        fixture(binary, args.fixture, args.output)
        return
    text_rva, text = text_section(binary)
    found = []
    for rule in (grain_site, combat_site):
        patch = rule(binary, text_rva, text)
        code = binary.read(patch['routine_rva'], patch['routine_size'])
        ext = externals(binary, code, patch['routine_rva'])
        found.append(dict(name=patch['name'], feature=patch['feature'], site=hex(patch['site']),
                          original=patch['original'].hex(), patched=patch['patched'].hex(),
                          routine=dict(rva=hex(patch['routine_rva']), size=patch['routine_size'],
                                       sha256=hashlib.sha256(code).hexdigest(),
                                       externals=[dict(kind=k, offset=hex(o), target=hex(t)) for k, o, t in ext])))
    report = dict(executable_sha256=binary.sha256, game_launched=False, status='discovery report, not a manifest',
                  code_patches=found)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'{len(found)} patch sites; wrote {args.output}')


if __name__ == '__main__':
    main()
