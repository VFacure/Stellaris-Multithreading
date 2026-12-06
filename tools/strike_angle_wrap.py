"""Discovery report and test fixture for feature strike_angle_wrap. Static only; the game is never launched.

    python tools/strike_angle_wrap.py --exe <stellaris.exe> --expected-sha256 <hash> --output <report.json>
    python tools/strike_angle_wrap.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json
                                      --output research/private/<id>

The strike craft manager's parallel pass runs one body per craft. The body opens by wrapping the angle from the craft's
heading to its new direction into [-B, B] (B = 314200, pi in fixed point) with two loops that subtract or add the
period P once per turn. The feature writes the loops' result in closed form over their 70 bytes
(src/strike_angle_wrap.hpp).

Rules, checked on the executable:

- The site: the loops' exact bytes (ORIGINAL; no relocation lies inside them), found once in the image.
- The body: the routine around the site. Its lines before the site (BEFORE) load the difference into rax and the period
  into r8 from one global; its hash is reviewed.
- No branch from outside the site lands inside it; the loops' own branches land only inside it or at its end.
- The period: the global has exactly one writer in the code, `mov qword ptr [global], 0x996b0`, so P is 628400, 2 B
  (2 pi). The closed form is exact for 0 < P <= 2B + 1; above that the loops' second half could undo part of the first.
  This proof is what lets the replacement hold P as a constant (it divides by it with a multiplication).
- After the site (AFTER): r10 is read (the result), rdx is written (cqo) before any read, and the flags are written
  (xor) before any read, so the replacement's rdx and flags are not observable.

The fixture strike_angle_wrap.bin holds the body.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

import capstone

from binary_query import Binary
from code_patches import text_section
import strike_craft_speed as speed

ORIGINAL = bytes.fromhex('4c8bd0483d58cb04007e1b0f1f4000660f1f840000000000492bc04c8bd0483d58cb04007ff24981faa834fbff7d17'
                         '660f1f8400000000004903c04c8bd0483da834fbff7cf2')
PERIOD = 0x996b0
BOUND = 0x4cb58                     # the loops' compare (pi), inside ORIGINAL
if not 0 < PERIOD <= 2 * BOUND + 1:
    raise SystemExit('the closed form is exact only for 0 < P <= 2B + 1')
BEFORE =('mov rax, qword ptr [r8]', 'mov r13, rdx', 'sub rax, qword ptr [rcx + 0x60]', 'mov rbp, rcx',
          'mov r8, qword ptr [G]')
AFTER = ('mov rbx, qword ptr [G]', 'mov rax, r10', 'cqo', 'movabs rcx, 0x29f16b11c6d1e109', 'mov r11, rax',
         'mov esi, 0xffffffff', 'xor r11, rdx')


def text_of(i):
    t = f'{i.mnemonic} {i.op_str}'.strip()
    if '[rip' in t:
        a = t.index('[rip')
        t = t[:a] + '[G]' + t[t.index(']', a) + 1:]
    return t


def rip_target(i):
    for op in i.operands:
        if op.type == capstone.CS_OP_MEM and op.mem.base == capstone.x86.X86_REG_RIP:
            return i.address + i.size + op.mem.disp
    return None


def global_writers(binary, text_rva, text, target):
    """(address, stored value or None) of every `mov qword ptr [rip+d], r64|imm32` storing to `target`."""
    found, k = [], text.find(b'\x48')
    while k >= 0:
        if k + 11 <= len(text) and text[k + 1] in (0x89, 0xc7) and text[k + 2] & 0xc7 == 0x05:
            size = 7 if text[k + 1] == 0x89 else 11
            if text_rva + k + size + struct.unpack_from('<i', text, k + 3)[0] == target:
                value = struct.unpack_from('<i', text, k + 7)[0] if text[k + 1] == 0xc7 else None
                found.append((text_rva + k, value))
        k = text.find(b'\x48', k + 1)
    return found


def main_discovery(binary):
    text_rva, text = text_section(binary)
    at = text.find(ORIGINAL)
    if at < 0 or text.find(ORIGINAL, at + 1) >= 0:
        raise SystemExit('the angle wrap loops are missing or not unique')
    site = text_rva + at
    begin, end = binary.enclosing(site)
    ins = list(binary.cs.disasm(binary.read(begin, end - begin), begin))
    if sum(i.size for i in ins) != end - begin:
        raise SystemExit(f'{begin:#x}: incomplete decode')
    before = [i for i in ins if i.address < site][-len(BEFORE):]
    if tuple(text_of(i) for i in before) != BEFORE or before[-1].address + before[-1].size != site:
        raise SystemExit(f'the lines before the site are {[text_of(i) for i in before]}')
    period_global = rip_target(before[-1])
    for i in ins:
        if (i.mnemonic.startswith('j') or i.mnemonic == 'call') and i.operands[0].type == capstone.CS_OP_IMM:
            goal, inside = i.operands[0].imm, site <= i.address < site + len(ORIGINAL)
            if not inside and site < goal < site + len(ORIGINAL):
                raise SystemExit(f'{i.address:#x} branches into the site')
            if inside and not site <= goal <= site + len(ORIGINAL):
                raise SystemExit(f'{i.address:#x}: a loop branch leaves the site')
    writers = global_writers(binary, text_rva, text, period_global)
    if len(writers) != 1 or writers[0][1] != PERIOD:
        raise SystemExit(f'the period global {period_global:#x} has writers {writers}, not one storing {PERIOD:#x}')
    after = [i for i in ins if i.address >= site + len(ORIGINAL)][:len(AFTER)]
    if tuple(text_of(i) for i in after) != AFTER or after[0].address != site + len(ORIGINAL):
        raise SystemExit(f'the lines after the site are {[text_of(i) for i in after]}')
    return dict(body=speed.describe(binary, begin, end - begin), site=hex(site), length=len(ORIGINAL),
                original=ORIGINAL.hex(), period_global=hex(period_global), period_writer=hex(writers[0][0]))


KIND_CODES = dict(call=0, jump=1, rip=2, gs=3)
REVIEWED_KEYS = ('body', 'site', 'length', 'original', 'period_global', 'period_writer')


def fixture(binary, manifest_path, output):
    """strike_angle_wrap.bin: b'SMTSAW01'; the body's rva, size and bytes, the external count, then per external its kind
    (0 call, 1 jump, 2 rip, 3 gs), offset and target."""
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    reviewed = manifest['strike_angle_wrap']
    found = main_discovery(binary)
    for key in REVIEWED_KEYS:
        if reviewed[key] != found[key]:
            raise SystemExit(f'strike_angle_wrap.{key}: the reviewed manifest says {reviewed[key]}, the code {found[key]}')
    r = reviewed['body']
    rva, size = int(r['rva'], 16), r['size']
    data = bytearray(b'SMTSAW01' + struct.pack('<QI', rva, size) + binary.read(rva, size) + struct.pack('<I', len(r['externals'])))
    for e in r['externals']:
        data += struct.pack('<IIQ', KIND_CODES[e['kind']], int(e['offset'], 16), int(e['target'], 16))
    output.mkdir(parents=True, exist_ok=True)
    (output / 'strike_angle_wrap.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='strike_angle_wrap.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'strike_angle_wrap_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print('Wrote strike_angle_wrap.bin; game was not launched')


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
                  strike_angle_wrap=main_discovery(binary))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    s = report['strike_angle_wrap']
    print(f'body {s["body"]["rva"]}, site {s["site"]}, period {s["period_global"]} written once at {s["period_writer"]}; '
          f'wrote {args.output}')


if __name__ == '__main__':
    main()
