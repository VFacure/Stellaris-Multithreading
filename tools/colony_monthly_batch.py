"""Check the colony monthly batch of one reviewed build against the executable, and extract the test fixture
(Caspar, feature colony_monthly_batch; adopted from stellaris-perf by Yidhar, MIT). Static only; never runs the game.

    python tools/colony_monthly_batch.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json
                                         [--output research/private/<id>/colony_monthly_batch_verification.json]
    python tools/colony_monthly_batch.py --exe <stellaris.exe> --manifest <manifest.json> --fixture research/private/<id>

The feature freezes a colony's modifier node while its monthly pass runs and makes the refreshes the pass forces once,
when the pass ends (src/colony_batch.hpp). This tool checks, from the instructions:

- the pass has exactly one direct caller, the reviewed `pass_call`, which passes three arguments and calls only for a
  colony whose clear-node flag is not set;
- every cached-value site is a `call_length`-byte call of the cached-values routine for the colony's modifier at
  `colony_modifier`. Just before it the colony's node at `colony_node` is cleared when bit `clear_node_bit` of
  `colony_flags` is set and rebuilt otherwise; just after it the colony is invalidated when the routine answers true;
- every pop group site is a `call_length`-byte call of the rebuild routine for a node at `group_node` of an object;
- the rebuild routine returns at once for a node whose dirty byte at `node_dirty` is clear;
- the invalidate routine sets the dirty byte of the node at `colony_node` of its argument;
- the flush is the routine the task trace observes as `modifier_flush`, and it consumes the manager's pending byte
  only after its busy test, so a flush that is not made leaves the pending work for the next one.

Exit code 0 when every fact holds, 1 with the first that does not. The fixture colony_monthly_batch.bin holds the
rebuild, clear and invalidate routines and every site's routine with their external references; the test runs them.
"""
import argparse
import hashlib
import json
import re
import struct
from pathlib import Path

import capstone

from binary_query import Binary
from code_patches import external_records
from extract_test_kernels import externals

ROUTINES = ('monthly_pass', 'rebuild', 'cached_values', 'flush', 'clear', 'invalidate', 'pass_caller')
# The routines the test runs, in fixture order; every site's routine follows, once each.
FIXTURE_ROUTINES = ('rebuild', 'clear', 'invalidate')
SITE_LISTS = ('cached_sites', 'group_sites')
FLUSH_TRACE_NAME = 'modifier_flush'


def fail(message):
    raise SystemExit(f'colony_monthly_batch: {message}')


def number(section, key):
    return int(section[key], 16)


def load_routine(binary, name, routine):
    rva, size = int(routine['rva'], 16), routine['size']
    code = binary.read(rva, size)
    if len(code) != size or hashlib.sha256(code).hexdigest() != routine['sha256']:
        fail(f'{name}: bytes differ from the reviewed manifest')
    if externals(binary, code, rva) != [(e['kind'], int(e['offset'], 16), int(e['target'], 16)) for e in routine['externals']]:
        fail(f'{name}: external references differ from the manifest')
    return rva, code


def listing_of(binary, name, routine):
    rva, code = load_routine(binary, name, routine)
    return list(binary.cs.disasm(code, rva))


def text(ins):
    return f'{ins.mnemonic} {ins.op_str}'


def direct_target(ins):
    return ins.operands[0].imm if ins.operands and ins.operands[0].type == capstone.CS_OP_IMM else None


def call_at(listing, at, target, length, what):
    index = next((n for n, ins in enumerate(listing) if ins.address == at), None)
    if index is None or listing[index].mnemonic != 'call' or direct_target(listing[index]) != target or listing[index].size != length:
        fail(f'{what}: not a {length}-byte call of {target:#x}')
    return index


def check_pass_caller(binary, section, facts):
    monthly = number(section['monthly_pass'], 'rva')
    callers = [int(found['rva'], 16) for found in binary.address_refs(monthly) if found['kind'] == 'branch_candidate'
               and binary.read(int(found['rva'], 16), 1) == b'\xe8']
    at = number(section, 'pass_call')
    if callers != [at]:
        fail(f'the pass must have one direct caller, the reviewed pass_call; found {[hex(c) for c in callers]}')
    listing = listing_of(binary, 'pass_caller', section['pass_caller'])
    index = call_at(listing, at, monthly, section['call_length'], 'pass_call')
    before = [text(i) for i in listing[max(0, index - 8):index]]
    flags, bit = number(section, 'colony_flags'), section['clear_node_bit']
    loads = [m.group(1) for line in before for m in [re.fullmatch(rf'mov eax, dword ptr \[(r\w+) \+ {flags:#x}\]', line)] if m]
    if len(loads) != 1:
        fail('pass_call: the colony flags are not read just before the call')
    colony = loads[0]
    start = before.index(f'mov eax, dword ptr [{colony} + {flags:#x}]')
    guard = before[start + 1:start + 4]
    if guard[:2] != [f'shr eax, {bit}', 'test al, 1'] or not guard[2].startswith('jne '):
        fail('pass_call: the call is not skipped when the clear-node flag is set')
    arguments = before[start + 4:]
    if f'mov rcx, {colony}' not in arguments or not any(re.fullmatch(r'mov rdx, r\w+', line) for line in arguments) or \
            not any(re.fullmatch(r'mov r8, r\w+', line) for line in arguments) or any(' r9' in line.split(',')[0] for line in arguments):
        fail('pass_call: the call does not pass the colony and two more arguments')
    facts.append(f'pass_call {at:#x}: the only direct call of the pass, three arguments, skipped when bit {bit} of '
                 f'colony {flags:#x} is set')


def check_cached_sites(binary, section, facts):
    cached, rebuild = number(section['cached_values'], 'rva'), number(section['rebuild'], 'rva')
    clear, invalidate = number(section['clear'], 'rva'), number(section['invalidate'], 'rva')
    node, modifier, flags = (number(section, key) for key in ('colony_node', 'colony_modifier', 'colony_flags'))
    bit = section['clear_node_bit']
    for site in section['cached_sites']:
        what = f'cached site {site["site"]}'
        listing = listing_of(binary, what, site['routine'])
        index = call_at(listing, int(site['site'], 16), cached, section['call_length'], what)
        if index < 9 or index + 4 >= len(listing):
            fail(f'{what}: the refresh around the call does not fit in its routine')
        match = re.fullmatch(rf'lea rdx, \[(r\w+) \+ {modifier:#x}\]', text(listing[index - 2]))
        if not match or text(listing[index - 1]) != f'mov rcx, {match.group(1)}':
            fail(f'{what}: the call is not given the colony and its modifier at {modifier:#x}')
        colony = match.group(1)
        refresh = listing[index - 10:index - 2]
        wanted = [f'mov eax, dword ptr [{colony} + {flags:#x}]', f'lea rcx, [{colony} + {node:#x}]', f'shr eax, {bit}',
                  'test al, 1', None, None, None, None]
        lines = [text(i) for i in refresh]
        if lines[:4] != wanted[:4] or refresh[4].mnemonic != 'je' or direct_target(refresh[4]) != refresh[7].address or \
                refresh[5].mnemonic != 'call' or direct_target(refresh[5]) != clear or refresh[6].mnemonic != 'jmp' or \
                direct_target(refresh[6]) != listing[index - 2].address or refresh[7].mnemonic != 'call' or \
                direct_target(refresh[7]) != rebuild:
            fail(f'{what}: the node at {node:#x} is not cleared or rebuilt by the flag just before the call')
        after = listing[index + 1:index + 5]
        if text(after[0]) != 'test al, al' or after[1].mnemonic != 'je' or text(after[2]) != f'mov rcx, {colony}' or \
                after[3].mnemonic != 'call' or direct_target(after[3]) != invalidate:
            fail(f'{what}: the colony is not invalidated when the routine answers true')
        facts.append(f'{what}: node {node:#x} cleared (bit {bit} of {flags:#x}) or rebuilt, cached values of modifier '
                     f'{modifier:#x}, invalidated when they changed')


def check_group_sites(binary, section, facts):
    rebuild, group = number(section['rebuild'], 'rva'), number(section, 'group_node')
    for site in section['group_sites']:
        what = f'group site {site["site"]}'
        listing = listing_of(binary, what, site['routine'])
        index = call_at(listing, int(site['site'], 16), rebuild, section['call_length'], what)
        if index == 0 or not re.fullmatch(rf'lea rcx, \[r\w+ \+ {group:#x}\]', text(listing[index - 1])):
            fail(f'{what}: the node rebuilt is not the one at {group:#x} of an object')
        facts.append(f'{what}: rebuilds the node at {group:#x} of a pop group')


def check_node_routines(binary, section, facts):
    dirty, node = number(section, 'node_dirty'), number(section, 'colony_node')
    rebuild = [text(i) for i in listing_of(binary, 'rebuild', section['rebuild'])]
    load = f'movzx eax, byte ptr [rcx + {dirty:#x}]'
    if load not in rebuild:
        fail(f'rebuild: the dirty byte is not read at node {dirty:#x}')
    at = rebuild.index(load)
    tail = [line for line in rebuild[at + 1:at + 4] if line != 'nop ']
    if tail[0] != 'test al, al' or not tail[1].startswith('je ') or any(line.startswith('call') for line in rebuild[:at]):
        fail('rebuild: a clean node is not left at once')
    facts.append(f'rebuild: returns at once when the dirty byte at {dirty:#x} is clear')

    invalidate = [text(i) for i in listing_of(binary, 'invalidate', section['invalidate'])]
    match = next((m for line in invalidate for m in [re.fullmatch(rf'lea (r\w+), \[rcx \+ {node:#x}\]', line)] if m), None)
    if not match or 'mov eax, 1' not in invalidate or f'xchg byte ptr [{match.group(1)} + {dirty:#x}], al' not in invalidate:
        fail(f'invalidate: the dirty byte of the node at {node:#x} is not set')
    facts.append(f'invalidate: sets the dirty byte of the node at colony {node:#x}')
    load_routine(binary, 'clear', section['clear'])
    load_routine(binary, 'cached_values', section['cached_values'])


def check_flush(binary, manifest, section, facts):
    traced = [t for t in manifest['trace']['targets'] if t['name'] == FLUSH_TRACE_NAME]
    if len(traced) != 1 or traced[0]['rva'] != section['flush']['rva'] or traced[0]['sha256'] != section['flush']['sha256']:
        fail(f'the flush is not the routine the task trace observes as {FLUSH_TRACE_NAME}')
    listing = listing_of(binary, 'flush', section['flush'])
    exchanges = [n for n, ins in enumerate(listing) if ins.mnemonic == 'xchg' and re.fullmatch(r'byte ptr \[rcx \+ 0x[0-9a-f]+\], al', ins.op_str)]
    if len(exchanges) < 2 or any(ins.mnemonic == 'call' for ins in listing[:exchanges[1]]):
        fail('flush: the busy and pending bytes are not exchanged before its first call')
    busy, pending = listing[exchanges[0]], listing[exchanges[1]]
    if text(listing[exchanges[0] - 1]) != 'mov eax, 1' or text(listing[exchanges[0] + 1]) != 'test al, al' or \
            not listing[exchanges[0] + 2].mnemonic == 'jne' or text(listing[exchanges[1] + 1]) != 'test al, al':
        fail('flush: the pending byte is not consumed after the busy test')
    facts.append(f'flush: the trace target {FLUSH_TRACE_NAME}; busy {busy.op_str.split("+ ")[1].split("]")[0]} tested, '
                 f'then pending {pending.op_str.split("+ ")[1].split("]")[0]} consumed')


def verify(binary, manifest):
    section = manifest['colony_monthly_batch']
    facts = []
    load_routine(binary, 'monthly_pass', section['monthly_pass'])
    check_pass_caller(binary, section, facts)
    check_cached_sites(binary, section, facts)
    check_group_sites(binary, section, facts)
    check_node_routines(binary, section, facts)
    check_flush(binary, manifest, section, facts)
    return facts


def fixture_routines(section):
    routines = [section[name] for name in FIXTURE_ROUTINES]
    seen = {routine['rva'] for routine in routines}
    for name in SITE_LISTS:
        for site in section[name]:
            if site['routine']['rva'] not in seen:
                seen.add(site['routine']['rva'])
                routines.append(site['routine'])
    return routines


def fixture(binary, manifest, output):
    """colony_monthly_batch.bin: b'SMTCMB01', a routine count, then per routine: rva, size, external count, the bytes,
    and (kind, offset, displacement offset, target) per external. The routines of FIXTURE_ROUTINES, then every site's
    routine once, in manifest order."""
    routines = fixture_routines(manifest['colony_monthly_batch'])
    data = bytearray(b'SMTCMB01' + struct.pack('<I', len(routines)))
    for index, routine in enumerate(routines):
        rva, code = load_routine(binary, f'routine {index}', routine)
        records = external_records(binary, code, rva)
        data += struct.pack('<QII', rva, len(code), len(records)) + code
        for kind, offset, disp, target in records:
            data += struct.pack('<IIIQ', kind, offset, disp, target)
    output.mkdir(parents=True, exist_ok=True)
    (output / 'colony_monthly_batch.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='colony_monthly_batch.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'colony_monthly_batch_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print('Wrote colony_monthly_batch.bin; game was not launched')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', required=True)
    parser.add_argument('--manifest', type=Path, required=True)
    parser.add_argument('--fixture', type=Path)
    parser.add_argument('--output', type=Path)
    args = parser.parse_args()
    manifest = json.loads(args.manifest.read_text(encoding='utf-8'))
    try:
        binary = Binary(args.exe, expected_sha256=manifest['executable']['sha256'])
    except ValueError as error:
        raise SystemExit(str(error))
    if args.fixture:
        fixture(binary, manifest, args.fixture)
        return
    facts = verify(binary, manifest)
    if args.output:
        report = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                      status='passed', facts=facts)
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'colony_monthly_batch: {len(facts)} facts hold on {manifest["build_id"]}; game was not launched')


if __name__ == '__main__':
    main()
