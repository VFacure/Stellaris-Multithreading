"""Discovery report and test fixture for feature inline_id_scan: every inlined int32 id search loop in the executable.
Static only; the game is never launched.

    python tools/inline_id_scan.py --exe <stellaris.exe> --expected-sha256 <hash> --output <report.json>
    python tools/inline_id_scan.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json --output research/private/<id>

The engine inlines its modifier lookup's id search (and other "first slot holding this id" searches) as one loop:

  LOOP: movsxd D, I                         D = I, sign-extended
        cmp dword ptr [A + D*4], K          the id in slot I
        je FOUND
        inc I
        cmp I, N
        jl LOOP
  EXIT:

A do-while: slot I is compared once even when I >= N on entry. At FOUND, I and D hold the slot and the flags are the
equal compare's; at EXIT, I = N, D = N - 1 sign-extended and the flags are those of `cmp I, N`. The runtime
(src/inline_id_scan.cpp) jumps from LOOP to a thunk built from the loop's own instruction bytes that leaves exactly
that, scanning four slots per step with SSE2 and never reading at or past N except where the loop does (its first slot).

A site is accepted only in that exact shape: D and I, A, K and N five distinct registers (none rsp), I, K and N 32-bit,
D 64-bit, the compare's memory operand [A + D*4] with no displacement or segment, the je and the jl's targets known
(the jl's is LOOP). Every candidate of the shape's bytes that is refused is listed with its reason. For each site the
report records its routine (rva, size, sha256), LOOP, FOUND, EXIT, the registers, the offsets and lengths of the loop's
instructions, and how many bytes of whole instructions at LOOP the 5-byte jump covers (the movsxd and the compare); it
proves that no branch of the routine lands inside that run except at LOOP.
"""
import argparse
import hashlib
import json
import re
import struct
from pathlib import Path

import capstone
from capstone import x86

from binary_query import Binary
from code_patches import text_section
from ship_daily import routine_size

# movsxd D, I (REX.W) ; [REX] cmp r/m32, r32 with a SIB ; je rel8|rel32 ; [REX] inc r32 ; [REX] cmp r32, r32 ; jl rel8|rel32
CANDIDATE = re.compile(rb'(?=[\x48-\x4f]\x63[\xc0-\xff][\x40-\x4f]?\x39[\x04-\x3c][\x00-\xff](?:\x74.|\x0f\x84....)'
                       rb'[\x40-\x4f]?\xff[\xc0-\xc7][\x40-\x4f]?[\x39\x3b][\xc0-\xff](?:\x7c.|\x0f\x8c....))', re.S)
REG64 = {x86.X86_REG_RAX: 0, x86.X86_REG_RCX: 1, x86.X86_REG_RDX: 2, x86.X86_REG_RBX: 3, x86.X86_REG_RSP: 4,
         x86.X86_REG_RBP: 5, x86.X86_REG_RSI: 6, x86.X86_REG_RDI: 7, x86.X86_REG_R8: 8, x86.X86_REG_R9: 9,
         x86.X86_REG_R10: 10, x86.X86_REG_R11: 11, x86.X86_REG_R12: 12, x86.X86_REG_R13: 13, x86.X86_REG_R14: 14,
         x86.X86_REG_R15: 15}
REG32 = {x86.X86_REG_EAX: 0, x86.X86_REG_ECX: 1, x86.X86_REG_EDX: 2, x86.X86_REG_EBX: 3, x86.X86_REG_ESP: 4,
         x86.X86_REG_EBP: 5, x86.X86_REG_ESI: 6, x86.X86_REG_EDI: 7, x86.X86_REG_R8D: 8, x86.X86_REG_R9D: 9,
         x86.X86_REG_R10D: 10, x86.X86_REG_R11D: 11, x86.X86_REG_R12D: 12, x86.X86_REG_R13D: 13, x86.X86_REG_R14D: 14,
         x86.X86_REG_R15D: 15}


def reg_operand(op, table):
    return table.get(op.reg) if op.type == capstone.CS_OP_REG else None


def match(ins):
    """ins: six decoded instructions at a candidate. Returns (site dict, None) or (None, reason)."""
    m, c, je, inc, c2, jl = ins
    if (m.mnemonic, c.mnemonic, je.mnemonic, inc.mnemonic, c2.mnemonic, jl.mnemonic) != \
            ('movsxd', 'cmp', 'je', 'inc', 'cmp', 'jl'):
        return None, 'not the loop'
    d, i = reg_operand(m.operands[0], REG64), reg_operand(m.operands[1], REG32)
    if d is None or i is None:
        return None, 'movsxd operands'
    mem, k_op = c.operands
    if mem.type != capstone.CS_OP_MEM or mem.size != 4 or k_op.type != capstone.CS_OP_REG:
        return None, 'compare operands'
    a = REG64.get(mem.mem.base)
    if a is None or REG64.get(mem.mem.index) != d or mem.mem.scale != 4 or mem.mem.disp != 0 or mem.mem.segment != 0:
        return None, 'compare memory operand'
    k = REG32.get(k_op.reg)
    if k is None:
        return None, 'compare key register'
    if reg_operand(inc.operands[0], REG32) != i:
        return None, 'inc register'
    if reg_operand(c2.operands[0], REG32) != i or c2.operands[1].type != capstone.CS_OP_REG:
        return None, 'count compare'
    n = REG32.get(c2.operands[1].reg)
    if n is None:
        return None, 'count register'
    if len({a, d, i, k, n}) != 5 or 4 in (a, d, i, k, n):
        return None, 'registers not five distinct (or rsp)'
    if jl.operands[0].imm != m.address:
        return None, 'jl does not close the loop'
    loop = m.address
    return dict(loop=loop, found=je.operands[0].imm, exit=jl.address + jl.size, a=a, d=d, i=i, k=k, n=n,
                cover=m.size + c.size,
                parts=dict(movsxd=[0, m.size], compare=[c.address - loop, c.size], je=[je.address - loop, je.size],
                           inc=[inc.address - loop, inc.size], count=[c2.address - loop, c2.size],
                           jl=[jl.address - loop, jl.size])), None


def discover(binary):
    text_rva, code = text_section(binary)
    sites, refused, seen = [], [], set()
    for hit in CANDIDATE.finditer(code):
        rva = text_rva + hit.start()
        span = binary.enclosing(rva)
        if not span:
            refused.append(dict(rva=hex(rva), reason='no unwind entry'))
            continue
        start, end = span
        decoded = list(binary.cs.disasm(binary.read(start, end - start), start))
        k = next((j for j, x in enumerate(decoded) if x.address == rva), None)
        if k is None or k + 6 > len(decoded):
            refused.append(dict(rva=hex(rva), reason='not an instruction boundary'))
            continue
        site, reason = match(decoded[k:k + 6])
        if site is None:
            if reason != 'not the loop':
                refused.append(dict(rva=hex(rva), reason=reason))
            continue
        if site['loop'] in seen:
            continue
        seen.add(site['loop'])
        size = routine_size(binary, start) if start in binary.starts else end - start
        whole = list(binary.cs.disasm(binary.read(start, size), start))
        inside = [x.address for x in whole if (x.mnemonic.startswith('j') or x.mnemonic == 'call') and
                  x.operands and x.operands[0].type == capstone.CS_OP_IMM and
                  site['loop'] < x.operands[0].imm < site['loop'] + site['cover']]
        if inside:
            refused.append(dict(rva=hex(rva), reason=f'branches land inside the covered run: {[hex(a) for a in inside]}'))
            continue
        if not start <= site['found'] < start + size or not start <= site['exit'] <= start + size:
            refused.append(dict(rva=hex(rva), reason='an exit outside the routine'))
            continue
        # `site` and `length`: the whole loop, the range this feature claims (the thunk copies all of it, so no other
        # feature may write inside it; tools/hook_overlaps.py reads these two keys).
        sites.append(dict(routine=dict(rva=hex(start), size=size, sha256=hashlib.sha256(binary.read(start, size)).hexdigest()),
                          loop=hex(site['loop']), found=hex(site['found']), exit=hex(site['exit']),
                          a=site['a'], d=site['d'], i=site['i'], k=site['k'], n=site['n'], cover=site['cover'],
                          parts=site['parts'], site=hex(site['loop']), length=site['exit'] - site['loop']))
    sites.sort(key=lambda s: int(s['loop'], 16))
    return dict(sites=sites, routines=len({s['routine']['rva'] for s in sites}), refused=refused)


def fixture(binary, manifest_path, output):
    """inline_id_scan.bin: b'SMTIDS01', the routine count; per distinct routine of the reviewed sites: rva, size, bytes."""
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    reviewed = manifest['inline_id_scan']['sites']
    found = discover(binary)['sites']
    if json.dumps(reviewed, sort_keys=True) != json.dumps(found, sort_keys=True):
        raise SystemExit('inline_id_scan.sites: the reviewed manifest and the code disagree')
    routines = {}
    for s in reviewed:
        routines[int(s['routine']['rva'], 16)] = s['routine']['size']
    data = bytearray(b'SMTIDS01' + struct.pack('<I', len(routines)))
    for rva, size in sorted(routines.items()):
        data += struct.pack('<QI', rva, size) + binary.read(rva, size)
    output.mkdir(parents=True, exist_ok=True)
    (output / 'inline_id_scan.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='inline_id_scan.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'inline_id_scan_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print('Wrote inline_id_scan.bin; game was not launched')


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
    report = dict(executable_sha256=binary.sha256, game_launched=False, inline_id_scan=discover(binary))
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    s = report['inline_id_scan']
    print(f'{len(s["sites"])} sites in {s["routines"]} routines, {len(s["refused"])} candidates refused; wrote {args.output}')


if __name__ == '__main__':
    main()
