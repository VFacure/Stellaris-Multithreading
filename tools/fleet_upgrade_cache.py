"""Discovery report and test fixture for feature fleet_upgrade_cache. Static only; the game is never launched.

    python tools/fleet_upgrade_cache.py --exe <stellaris.exe> --expected-sha256 <hash> --output <report.json>
    python tools/fleet_upgrade_cache.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json
                                        --output research/private/<id>

The idea is stellaris-perf's (Yidhar, MIT: fleet_upgrade_cache): keep the fleet window upgrade button's affordability
answer for a short while. Rules, checked on the executable:

- CanAffordUpgrade: the only routine that names both FLEET_UPGRADE_CANT_AFFORD_NOW_TOOLTIP and
  FLEET_UPGRADE_CANT_AFFORD_EVER_TOOLTIP. Its second argument (kept in r15) is the reason string.
- The CString append: the routine CanAffordUpgrade calls with the reason in rcx and a length in r8 (it writes the cost
  text). Its first instructions show where the string's text lives: `lea rbx, [rsi+N]`, the size at N+0x10.
- The button site: the call to CanAffordUpgrade inside the routine that names SHIPS_NOT_UPGRADABLE (the upgrade
  button's own checks). Every other caller is the simulation's upgrade command and is never answered from a cache.

The fixture fleet_upgrade_cache.bin holds the append routine with its external references (the test runs it), and the
CanAffordUpgrade and button span bytes (fingerprints only), from the reviewed manifest only.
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
from fleet_power_cache import call_sites, describe_routine, describe_span, rip_target, span_of, strings_in


def users_of(binary, text_rva, text, rva):
    spans = set()
    for begin, end in binary.functions:
        if not text_rva <= begin < text_rva + len(text):
            continue
        for ins in binary.cs.disasm(binary.read(begin, end - begin), begin):
            if ins.mnemonic == 'lea' and ins.operands[1].type == capstone.CS_OP_MEM and \
                    ins.operands[1].mem.base == x86.X86_REG_RIP and rip_target(ins, ins.operands[1]) == rva:
                spans.add((begin, end))
    return spans


def can_afford_upgrade(binary, text_rva, text):
    now = users_of(binary, text_rva, text, string_rva(binary, 'FLEET_UPGRADE_CANT_AFFORD_NOW_TOOLTIP'))
    ever = users_of(binary, text_rva, text, string_rva(binary, 'FLEET_UPGRADE_CANT_AFFORD_EVER_TOOLTIP'))
    both = now & ever
    if len(both) != 1:
        raise SystemExit(f'CanAffordUpgrade: {len(both)} routines name both tooltips (expected 1)')
    return both.pop()


def string_append(binary, afford):
    begin, end = afford
    found = set()
    window = []
    for ins in binary.cs.disasm(binary.read(begin, end - begin), begin):
        if ins.mnemonic == 'call' and ins.operands[0].type == capstone.CS_OP_IMM:
            text = [f'{i.mnemonic} {i.op_str}' for i in window[-3:]]
            if text and text[-1] == 'mov rcx, r15' and any(t.startswith('mov r8, ') for t in text[:-1]):
                found.add(ins.operands[0].imm)
            window = []
            continue
        window.append(ins)
    if len(found) != 1:
        raise SystemExit(f'append: {len(found)} routines take the reason with a length (expected 1)')
    target = found.pop()
    head = [f'{i.mnemonic} {i.op_str}' for i in binary.cs.disasm(binary.read(target, 0x30), target)]
    offsets = [h for h in head if h.startswith('lea rbx, [rsi + ')]
    if len(offsets) != 1:
        raise SystemExit('append: the text offset is not the expected `lea rbx, [rsi+N]`')
    return target, int(offsets[0].split('+ ')[1].rstrip(']'), 0)


def fixture(binary, manifest_path, output):
    """fleet_upgrade_cache.bin: b'SMTUPG01'; the append routine (size, external count, bytes, then (kind, offset,
    displacement offset, target) per external); the afford routine (size, bytes); the site count; per site: site rva,
    span rva, span size, span bytes."""
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    cache = manifest['fleet_upgrade_cache']
    data = bytearray(b'SMTUPG01')
    for name in ('append', 'afford'):
        routine = cache[name]
        rva, size = int(routine['rva'], 16), routine['size']
        code = binary.read(rva, size)
        if len(code) != size or hashlib.sha256(code).hexdigest() != routine['sha256']:
            raise SystemExit(f'{name}: bytes differ from the reviewed manifest')
        if externals(binary, code, rva) != [(e['kind'], int(e['offset'], 16), int(e['target'], 16)) for e in routine['externals']]:
            raise SystemExit(f'{name}: external references differ from the manifest')
        if name == 'append':
            records = external_records(binary, code, rva)
            data += struct.pack('<II', size, len(records)) + code
            for kind, offset, disp, target in records:
                data += struct.pack('<IIIQ', kind, offset, disp, target)
        else:
            data += struct.pack('<I', size) + code
    afford = int(cache['afford']['rva'], 16)
    data += struct.pack('<I', len(cache['sites']))
    for site in cache['sites']:
        at = int(site['site'], 16)
        span = site['routine']
        begin, length = int(span['rva'], 16), span['size']
        body = binary.read(begin, length)
        if hashlib.sha256(body).hexdigest() != span['sha256'] or (begin, begin + length) != span_of(binary, at):
            raise SystemExit(f'site {site["site"]}: span differs from the reviewed manifest')
        if body[at - begin] != 0xe8 or at + 5 + struct.unpack_from('<i', body, at - begin + 1)[0] != afford:
            raise SystemExit(f'site {site["site"]}: not a call to CanAffordUpgrade')
        data += struct.pack('<QQI', at, begin, length) + body
    output.mkdir(parents=True, exist_ok=True)
    (output / 'fleet_upgrade_cache.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='fleet_upgrade_cache.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'fleet_upgrade_cache_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8',
                                                             newline='\n')
    print('Wrote fleet_upgrade_cache.bin; game was not launched')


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
    afford = can_afford_upgrade(binary, text_rva, text)
    append, text_offset = string_append(binary, afford)
    sites = []
    for site in call_sites(text_rva, text, afford[0]):
        begin, end = span_of(binary, site)
        names = strings_in(binary, begin, end)
        sites.append(dict(site=hex(site), routine=describe_span(binary, site), button='SHIPS_NOT_UPGRADABLE' in names,
                          strings=names[:16]))
    if sum(s['button'] for s in sites) != 1:
        raise SystemExit('button: not exactly one caller names SHIPS_NOT_UPGRADABLE')
    report = dict(executable_sha256=binary.sha256, game_launched=False, status='discovery report, not a manifest',
                  fleet_upgrade_cache=dict(afford=describe_routine(binary, afford[0]), append=describe_routine(binary, append),
                                           reason_text_offset=hex(text_offset), call_sites=sites))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'CanAffordUpgrade {afford[0]:#x}, append {append:#x} (text at +{text_offset:#x}), {len(sites)} call sites; '
          f'wrote {args.output}')


if __name__ == '__main__':
    main()
