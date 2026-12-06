"""Discovery report and test fixture for feature fixed_sine. Static only; the game is never launched.

    python tools/fixed_sine.py --exe <stellaris.exe> --expected-sha256 <hash> --output <report.json>
    python tools/fixed_sine.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json --output research/private/<id>

The engine's fixed-point sine and cosine reduce the angle to [0, pi/2] and call one routine, the series: three terms of
x - x^3/3! + x^5/5!, each the power divided by its factorial with a 64-bit idiv, and after each term the pair of
fixed-point products that raises the power by x^2. The feature writes the routine's body again with the terms divided by
the constants 6 and 120 (src/fixed_sine.hpp): its prologue and epilogue stay, and so does its pair of products, copied
from the routine itself. At the return every register and flag holds what the engine's routine leaves, so no caller can
tell the two apart.

Rules, checked on the executable:

- The routine: the one unwind entry of SIZE bytes whose bytes hash to SHA256 (the same bytes on 4.6.0 and 4.6.1).
- Its unwind data is exactly UNWIND (version 1, no handler, no chained entry, a prologue of PROLOGUE bytes, no frame
  register), and no other unwind entry overlaps the routine: the kept prologue and epilogue keep it true.
- It is self-contained: no RIP-relative operand, no call, and every branch lands inside it.
- Its pair of products, at PAIR, holds the bytes the replacement copies (PAIR_SHA256).
- Nothing outside it branches into it except to its entry (rel32 calls, jumps and conditional jumps anywhere, rel8
  jumps nearby, each at an instruction boundary of its own routine), and no aligned 8-byte pointer or 4-byte RVA in
  the image's data names an address past its entry.

The report names the routine (`series`) and the range the feature writes: `site` (the routine's entry + PROLOGUE) and
`length` (PATCH_LENGTH bytes, to the routine's end). The fixture fixed_sine.bin holds the routine.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

import capstone
from capstone import x86

from binary_query import Binary
from code_patches import text_section
import strike_craft_speed as speed

SIZE = 464
SHA256 = 'bf32fc10f9c29189298998a014149dadb839b65a26f069a89560e96c3f777748'
PROLOGUE = 0x1d
PATCH_LENGTH = SIZE - PROLOGUE
UNWIND = bytes.fromhex('011d0b00' '1d6409001d5408001d3407001df01be019d017c015700000')
# The pair of products the replacement copies: [+0x77, +0x7b) and [+0x7f, +0x191); the 4 bytes between them are the
# engine's `cmove rsi, rcx` of the sum, which the replacement leaves out.
PAIR = ((0x77, 0x7b), (0x7f, 0x191))
PAIR_SHA256 = '04155663cdf6aef031d82b656ec4bab5bb0614b3f4b802c1409a6a1a9fd3e239'
IMAGE_BASE = 0x140000000


def find_routine(binary):
    found = [(b, e) for b, e in binary.functions
             if e - b == SIZE and hashlib.sha256(binary.read(b, SIZE)).hexdigest() == SHA256]
    if len(found) != 1:
        raise SystemExit(f'the sine series: {len(found)} routines of {SIZE} bytes hash to {SHA256[:16]}..., not one')
    return found[0]


def check_unwind(binary, begin, end):
    rows = [(b, e) for b, e in binary.functions if b < end and e > begin]
    if rows != [(begin, end)]:
        raise SystemExit(f'unwind entries over the routine: {[(hex(b), hex(e)) for b, e in rows]}')
    entry = next(e for e in binary.pe.DIRECTORY_ENTRY_EXCEPTION if e.struct.BeginAddress == begin)
    data = binary.read(entry.struct.UnwindData, len(UNWIND))
    if data != UNWIND:
        raise SystemExit(f'the unwind data is {data.hex()}, not {UNWIND.hex()}')


def check_self_contained(binary, begin, end):
    ins = list(binary.cs.disasm(binary.read(begin, end - begin), begin))
    if sum(i.size for i in ins) != end - begin:
        raise SystemExit('the routine does not decode in full')
    for i in ins:
        if i.mnemonic == 'call':
            raise SystemExit(f'{i.address:#x}: a call')
        for op in i.operands:
            if op.type == capstone.CS_OP_MEM and op.mem.base == x86.X86_REG_RIP:
                raise SystemExit(f'{i.address:#x}: a RIP-relative operand')
        if i.group(capstone.CS_GRP_JUMP):
            if i.operands[0].type != capstone.CS_OP_IMM or not begin <= i.operands[0].imm < end:
                raise SystemExit(f'{i.address:#x}: a branch out of the routine')
    return ins


def pair_bytes(binary, begin):
    return b''.join(binary.read(begin + a, b - a) for a, b in PAIR)


_starts = {}


def is_instruction(binary, address):
    """True when `address` starts an instruction of its routine's linear decode; True too (so it is checked) when no
    unwind entry covers it, since a leaf routine needs none."""
    span = binary.enclosing(address)
    if span is None:
        return True
    if span not in _starts:
        b, e = span
        _starts[span] = {i.address for i in binary.cs.disasm(binary.read(b, e - b), b)}
    return address in _starts[span]


def branch_sites(binary, text_rva, text, begin, end):
    """(address, target, mnemonic) of every branch from outside the routine landing in it."""
    sites = []
    for k in range(len(text) - 6):
        here = text_rva + k
        if begin <= here < end:
            continue
        op = text[k]
        if op in (0xe8, 0xe9):
            size, disp = 5, struct.unpack_from('<i', text, k + 1)[0]
        elif op == 0x0f and 0x80 <= text[k + 1] <= 0x8f:
            size, disp = 6, struct.unpack_from('<i', text, k + 2)[0]
        else:
            continue
        target = here + size + disp
        if begin <= target < end:
            i = next(binary.cs.disasm(text[k:k + size], here), None)
            if i is not None and i.size == size and is_instruction(binary, here):
                sites.append((here, target, i.mnemonic))
    for k in range(max(0, begin - text_rva - 130), min(len(text) - 2, end - text_rva + 130)):
        here = text_rva + k
        if begin <= here < end or not (text[k] == 0xeb or 0x70 <= text[k] <= 0x7f):
            continue
        target = here + 2 + struct.unpack_from('<b', text, k + 1)[0]
        if begin <= target < end:
            i = next(binary.cs.disasm(text[k:k + 2], here), None)
            if i is not None and i.size == 2 and is_instruction(binary, here):
                sites.append((here, target, i.mnemonic))
    return sites


def data_references(binary, begin, end):
    """Aligned 8-byte pointers and 4-byte RVAs naming an address past the routine's entry, outside code and unwind data."""
    found = []
    for s in binary.pe.sections:
        name = s.Name.rstrip(b'\0').decode(errors='replace')
        if s.Characteristics & 0x20000000 or name in ('.pdata', '.reloc'):
            continue
        raw = s.get_data()
        for k in range(0, len(raw) - 7, 8):
            v = struct.unpack_from('<Q', raw, k)[0] - IMAGE_BASE
            if begin < v < end:
                found.append((name, s.VirtualAddress + k, 'pointer', v))
        for k in range(0, len(raw) - 3, 4):
            v = struct.unpack_from('<I', raw, k)[0]
            if begin < v < end:
                found.append((name, s.VirtualAddress + k, 'rva', v))
    return found


def main_discovery(binary):
    text_rva, text = text_section(binary)
    begin, end = find_routine(binary)
    check_unwind(binary, begin, end)
    check_self_contained(binary, begin, end)
    pair = pair_bytes(binary, begin)
    if hashlib.sha256(pair).hexdigest() != PAIR_SHA256:
        raise SystemExit('the pair of products is not the reviewed one')
    sites = branch_sites(binary, text_rva, text, begin, end)
    inner = [s for s in sites if s[1] != begin]
    if inner:
        raise SystemExit(f'branches into the routine: {[(hex(a), hex(t), m) for a, t, m in inner]}')
    refs = data_references(binary, begin, end)
    if refs:
        raise SystemExit(f'data naming the routine\'s body: {[(s, hex(a), k, hex(v)) for s, a, k, v in refs]}')
    return dict(series=speed.describe(binary, begin, end - begin), site=hex(begin + PROLOGUE), length=PATCH_LENGTH,
                callers=[hex(a) for a, t, m in sorted(sites) if m == 'call'],
                entry_jumps=[hex(a) for a, t, m in sorted(sites) if m != 'call'])


KIND_CODES = dict(call=0, jump=1, rip=2, gs=3)
REVIEWED_KEYS = ('series', 'site', 'length')


def fixture(binary, manifest_path, output):
    """fixed_sine.bin: b'SMTFSN01'; the routine's rva, size and bytes."""
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    reviewed = manifest['fixed_sine']
    found = main_discovery(binary)
    for key in REVIEWED_KEYS:
        if reviewed[key] != found[key]:
            raise SystemExit(f'fixed_sine.{key}: the reviewed manifest says {reviewed[key]}, the code {found[key]}')
    rva, size = int(reviewed['series']['rva'], 16), reviewed['series']['size']
    data = b'SMTFSN01' + struct.pack('<QI', rva, size) + binary.read(rva, size)
    output.mkdir(parents=True, exist_ok=True)
    (output / 'fixed_sine.bin').write_bytes(data)
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='fixed_sine.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'fixed_sine_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print('Wrote fixed_sine.bin; game was not launched')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', required=True)
    parser.add_argument('--expected-sha256')
    parser.add_argument('--fixture', type=Path)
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
    report = dict(executable_sha256=binary.sha256, game_launched=False, status='discovery report, not a manifest',
                  fixed_sine=main_discovery(binary))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    s = report['fixed_sine']
    print(f'series {s["series"]["rva"]}, {len(s["callers"])} callers, {len(s["entry_jumps"])} jumps to its entry; '
          f'wrote {args.output}')


if __name__ == '__main__':
    main()
