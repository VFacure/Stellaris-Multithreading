"""Discovery report and test fixture for feature fleet_power_cache. Static only; the game is never launched.

    python tools/fleet_power_cache.py --exe <stellaris.exe> --expected-sha256 <hash> --output <report.json>
    python tools/fleet_power_cache.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json
                                      --output research/private/<id>

The idea is stellaris-perf's (Yidhar, MIT: ui_power_cache and fleet_manager_cache). The GUI asks CFleet::
CalcMilitaryPower for the same fleets every frame, and the routine sums every ship's power each time. Their port keys
the GUI's calls on a per-frame GUI context; ours keys them on the call site, so only reviewed GUI call sites are ever
answered from the cache.

Rules, checked on the executable:

- CalcMilitaryPower: the `fleet_power` trigger's value getter is the only routine that logs "Invalid scope for fleet
  power trigger in %s". For a fleet scope it calls one routine with the cached-per-ship flag set (`mov r9b, 1`) right
  before the call. That routine is CalcMilitaryPower (fleet, out, type, cached) -> out.
- Call sites: every `call` to it. The report gives, per site, the enclosing unwind span, the type and flag arguments
  when they are constants, and the strings that span references (widget names, GFX and localisation keys mark the
  GUI). A reviewer copies the GUI sites into the manifest; this tool never writes one.

The fixture fleet_power_cache.bin holds the power routine with its external references and every reviewed site's
span, from the reviewed manifest only.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

import capstone
from capstone import x86

from binary_query import Binary
from code_patches import external_records, string_rva, text_section
from extract_test_kernels import externals
from fleet_kernels import kernel_size

GETTER_LOG = 'Invalid scope for fleet power trigger in %s'


def rip_target(ins, op):
    return ins.address + ins.size + op.mem.disp


def span_of(binary, rva):
    span = binary.enclosing(rva)
    if not span:
        raise SystemExit(f'{rva:#x}: not inside an unwind-described span')
    return span


def calc_military_power(binary, text_rva, text):
    log = string_rva(binary, GETTER_LOG)
    users = set()
    for begin, end in binary.functions:
        if not text_rva <= begin < text_rva + len(text):
            continue
        for ins in binary.cs.disasm(binary.read(begin, end - begin), begin):
            if ins.mnemonic == 'lea' and ins.operands[1].type == capstone.CS_OP_MEM and \
                    ins.operands[1].mem.base == x86.X86_REG_RIP and rip_target(ins, ins.operands[1]) == log:
                users.add((begin, end))
    if len(users) != 1:
        raise SystemExit(f'fleet power getter: {len(users)} spans log the scope error (expected 1)')
    (begin, end), = users
    found = []
    recent = []
    for ins in binary.cs.disasm(binary.read(begin, end - begin), begin):
        if ins.mnemonic == 'call' and ins.operands[0].type == capstone.CS_OP_IMM:
            if any(r == ('mov', 'r9b, 1') for r in recent[-4:]):
                found.append(ins.operands[0].imm)
            recent = []
            continue
        recent.append((ins.mnemonic, ins.op_str))
    if len(found) != 1:
        raise SystemExit(f'fleet power getter: {len(found)} calls with the cached flag (expected 1)')
    return found[0], begin


def constant_arguments(binary, site):
    """type (r8d) and flag (r9b) when the instructions just before the call set them to constants."""
    span = span_of(binary, site)
    instructions = [i for i in binary.cs.disasm(binary.read(span[0], site - span[0]), span[0])]
    values = {}
    for ins in reversed(instructions[-8:]):
        if ins.mnemonic in ('call', 'ret', 'jmp'):
            break
        text = f'{ins.mnemonic} {ins.op_str}'
        if 'r9' not in values:
            if text in ('xor r9d, r9d',):
                values['r9'] = 0
            elif text.startswith('mov r9b, '):
                values['r9'] = int(ins.op_str.split(', ')[1], 0)
        if 'r8' not in values:
            if text == 'xor r8d, r8d':
                values['r8'] = 0
            elif text.startswith('mov r8d, ') and ins.operands[1].type == capstone.CS_OP_IMM:
                values['r8'] = ins.operands[1].imm
            elif text == 'lea r8d, [r9 + 1]':
                values['r8'] = 1
    return values.get('r8'), values.get('r9')


def strings_in(binary, begin, end):
    found = set()
    for ins in binary.cs.disasm(binary.read(begin, end - begin), begin):
        for op in ins.operands:
            if op.type == capstone.CS_OP_MEM and op.mem.base == x86.X86_REG_RIP:
                try:
                    raw = binary.read(rip_target(ins, op), 96).split(b'\0')[0]
                except Exception:      # a target outside the image's sections
                    continue
                if len(raw) >= 4 and all(32 <= c < 127 for c in raw):
                    found.add(raw.decode())
    return sorted(found)


def call_sites(text_rva, text, target):
    sites = []
    for i in range(len(text) - 5):
        if text[i] == 0xe8 and text_rva + i + 5 + struct.unpack_from('<i', text, i + 1)[0] == target:
            sites.append(text_rva + i)
    return sites


def describe_routine(binary, rva):
    size = kernel_size(binary, rva)
    code = binary.read(rva, size)
    return dict(rva=hex(rva), size=size, sha256=hashlib.sha256(code).hexdigest(),
                externals=[dict(kind=k, offset=hex(o), target=hex(t)) for k, o, t in externals(binary, code, rva)])


def describe_span(binary, site):
    begin, end = span_of(binary, site)
    return dict(rva=hex(begin), size=end - begin, sha256=hashlib.sha256(binary.read(begin, end - begin)).hexdigest())


def fixture(binary, manifest_path, output):
    """fleet_power_cache.bin: b'SMTPWR01'; the power routine (size, external count, bytes, then (kind, offset,
    displacement offset, target) per external); the site count; per site: site rva, span rva, span size, span bytes."""
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    cache = manifest['fleet_power_cache']
    power = cache['power']
    rva, size = int(power['rva'], 16), power['size']
    code = binary.read(rva, size)
    if len(code) != size or hashlib.sha256(code).hexdigest() != power['sha256']:
        raise SystemExit('power: bytes differ from the reviewed manifest')
    if externals(binary, code, rva) != [(e['kind'], int(e['offset'], 16), int(e['target'], 16)) for e in power['externals']]:
        raise SystemExit('power: external references differ from the manifest')
    records = external_records(binary, code, rva)
    data = bytearray(b'SMTPWR01' + struct.pack('<II', size, len(records)) + code)
    for kind, offset, disp, target in records:
        data += struct.pack('<IIIQ', kind, offset, disp, target)
    data += struct.pack('<I', len(cache['sites']))
    for site in cache['sites']:
        at = int(site['site'], 16)
        span = site['routine']
        begin, length = int(span['rva'], 16), span['size']
        body = binary.read(begin, length)
        if hashlib.sha256(body).hexdigest() != span['sha256'] or (begin, begin + length) != span_of(binary, at):
            raise SystemExit(f'site {site["site"]}: span differs from the reviewed manifest')
        if body[at - begin] != 0xe8 or at + 5 + struct.unpack_from('<i', body, at - begin + 1)[0] != rva:
            raise SystemExit(f'site {site["site"]}: not a call to the power routine')
        data += struct.pack('<QQI', at, begin, length) + body
    output.mkdir(parents=True, exist_ok=True)
    (output / 'fleet_power_cache.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='fleet_power_cache.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'fleet_power_cache_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8',
                                                           newline='\n')
    print('Wrote fleet_power_cache.bin; game was not launched')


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
    text_rva, text = text_section(binary)
    power, getter = calc_military_power(binary, text_rva, text)
    sites = []
    for site in call_sites(text_rva, text, power):
        begin, end = span_of(binary, site)
        kind, flag = constant_arguments(binary, site)
        sites.append(dict(site=hex(site), routine=describe_span(binary, site), type=kind, cached=flag,
                          strings=strings_in(binary, begin, end)[:24]))
    report = dict(executable_sha256=binary.sha256, game_launched=False, status='discovery report, not a manifest',
                  fleet_power_cache=dict(power=describe_routine(binary, power), getter_span=hex(getter),
                                         call_sites=sites))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'CalcMilitaryPower {power:#x}, {len(sites)} call sites; wrote {args.output}')


if __name__ == '__main__':
    main()
