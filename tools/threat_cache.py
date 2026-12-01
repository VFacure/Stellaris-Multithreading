"""Discovery report and test fixture for the AI threat day cache (second mask word: Feature2::ai_threat_day_cache,
backlog C8). Static only; the game is never launched.

    python tools/threat_cache.py --exe <stellaris.exe> --expected-sha256 <hash> --output <report.json>
    python tools/threat_cache.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json --output research/private/<id>

What the engine does (4.6.0):

- The system threat sum (here "threat"): (out, system, country, mode) -> out. It zeroes *out, reads the country's AI
  ratio (country+0x3888 -> +0x250), asks a per-(country, system) value (`mov edx,[system+ID] ; call Lookup`), then walks
  the system's two fleet id lists and adds CalcMilitaryPowerOfHostileFleet (`call Fleet`, the earlier threat estimate) of
  each fleet into *out. Its answer depends on the system, the country, the mode and the fleets of that moment.
- The script trigger `hostile_military_power` calls it once (mode -1). Every other direct caller is an AI routine
  (system hostility `SysHstl`, the military, colonisation and construction planners).

The feature keeps each answer per thread for one game day, only for AI countries and only for calls whose return address
is one of the reviewed AI call sites. The trigger, any other caller and every human country get the engine's routine.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

from binary_query import Binary
from code_patches import find_all, routine_of, string_rva, text_section
from extract_test_kernels import externals


def routine_record(binary, rva):
    start, size = routine_of(binary, rva, trim_tables=True)  # the fixture needs every reference decoded
    code = binary.read(start, size)
    return dict(rva=hex(start), size=size, sha256=hashlib.sha256(code).hexdigest(),
                externals=[dict(kind=k, offset=hex(o), target=hex(t)) for k, o, t in externals(binary, code, start)])


def rel32(binary, at):
    return at + 4 + struct.unpack('<i', binary.read(at, 4))[0]


def discover(binary):
    text_rva, text = text_section(binary)
    who = string_rva(binary, 'hostile_military_power who')
    loads = [h for h in find_all(text_rva, text, bytes.fromhex('4c8d0d00000000'), [True] * 3 + [False] * 4) if rel32(binary, h + 3) == who]
    if len(loads) != 1:
        raise SystemExit(f'hostile_military_power: {len(loads)} loads of the trigger name (expected 1)')
    trigger_start, trigger_size = routine_of(binary, loads[0])
    tcode = binary.read(trigger_start, trigger_size)
    tail = bytes.fromhex('41b9ffffffffe8')  # mov r9d,-1 ; call threat
    at = tcode.find(tail)
    if at < 0 or tcode.find(tail, at + 1) >= 0:
        raise SystemExit('hostile_military_power: expected one `mov r9d,-1 ; call` in the trigger')
    trigger_site = trigger_start + at + 6
    threat = rel32(binary, trigger_site + 1)
    start, size = routine_of(binary, threat)
    if start != threat:
        raise SystemExit('threat: the trigger does not call a routine start')
    code = binary.read(start, size)
    # The prologue's argument moves and the zeroed result (checked as bytes, in any order the compiler chose).
    for what, pattern in (('mov r15,r8', '4d8bf8'), ('mov r14,rcx', '4c8bf1'), ('mov qword [rcx],0', '48c70100000000'),
                          ('mov rbp,rdx', '488bea'), ('mov edi,r9d', '418bf9')):
        if bytes.fromhex(pattern) not in code[:0x40]:
            raise SystemExit(f'threat: the prologue lacks {what}')
    calls = [i for i in binary.cs.disasm(code, start) if i.mnemonic == 'call']
    targets = [c.operands[0].imm for c in calls]
    if len(targets) != 3 or targets[1] != targets[2]:
        raise SystemExit('threat: expected the lookup, then the fleet estimate twice')
    lookup, fleet = targets[0], targets[1]
    # mov edx,[rbp+ID] right before the lookup's call (within the 0x20 bytes before it).
    before = binary.read(calls[0].address - 0x20, 0x20)
    i = before.find(bytes.fromhex('8b55'))
    if i < 0:
        raise SystemExit('threat: no `mov edx,[rbp+ID]` before the lookup')
    system_id_offset = before[i + 2]
    # Every direct call of the routine; no jump reaches it.
    sites, jumps = [], []
    for h in find_all(text_rva, text, b'\xe8\0\0\0\0', [True, False, False, False, False]):
        if rel32(binary, h + 1) == threat:
            sites.append(h)
    for h in find_all(text_rva, text, b'\xe9\0\0\0\0', [True, False, False, False, False]):
        if rel32(binary, h + 1) == threat:
            jumps.append(h)
    if trigger_site not in sites or jumps:
        raise SystemExit('threat: the trigger site is not among the calls, or a jump reaches the routine')
    ai = []
    for s in sites:
        if s == trigger_site:
            continue
        r = routine_of(binary, s)
        starts = {x.address for x in binary.cs.disasm(binary.read(*r), r[0])}
        if s not in starts or s + 5 not in starts:
            raise SystemExit(f'threat: {s:#x} is not a whole call instruction')
        ai.append(dict(site=hex(s), original=binary.read(s, 5).hex(), routine=routine_record(binary, r[0])))
    return dict(threat=routine_record(binary, threat), fleet_estimate=hex(fleet), lookup=hex(lookup),
                system_id_offset=hex(system_id_offset), trigger=dict(site=hex(trigger_site), routine=hex(trigger_start)),
                sites=ai)


def strip_notes(value):
    if isinstance(value, dict):
        return {k: strip_notes(v) for k, v in value.items() if k != 'note'}
    if isinstance(value, list):
        return [strip_notes(v) for v in value]
    return value


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', required=True)
    parser.add_argument('--expected-sha256')
    parser.add_argument('--fixture', type=Path)
    parser.add_argument('--output', required=True, type=Path)
    args = parser.parse_args()
    expected = args.expected_sha256
    manifest = None
    if args.fixture:
        manifest = json.loads(args.fixture.read_text(encoding='utf-8'))
        expected = manifest['executable']['sha256']
    if not expected:
        parser.error('supply --expected-sha256 or --fixture')
    try:
        binary = Binary(args.exe, expected_sha256=expected)
    except ValueError as error:
        raise SystemExit(str(error))
    found = discover(binary)
    if manifest:
        if strip_notes(manifest.get('ai_threat_day_cache')) != found:
            raise SystemExit('ai_threat_day_cache: the manifest differs from the instructions')
        blocks = [found['threat']] + [s['routine'] for s in found['sites']]
        seen, data = set(), bytearray(b'SMTTHR01')
        unique = [b for b in blocks if not (b['rva'] in seen or seen.add(b['rva']))]
        data += struct.pack('<I', len(unique))
        for b in unique:
            rva, size = int(b['rva'], 16), b['size']
            data += struct.pack('<II', rva, size) + binary.read(rva, size)
        args.output.mkdir(parents=True, exist_ok=True)
        (args.output / 'threat_cache.bin').write_bytes(bytes(data))
        (args.output / 'threat_cache_fixture.json').write_text(json.dumps(
            dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                 fixture='threat_cache.bin', sha256=hashlib.sha256(data).hexdigest(), routines=len(unique)),
            indent=2) + '\n', encoding='utf-8', newline='\n')
        print(f'Wrote threat_cache.bin with {len(unique)} routines; game was not launched')
        return
    report = dict(executable_sha256=binary.sha256, game_launched=False, status='discovery report, not a manifest', **found)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'ai_threat_day_cache: threat {found["threat"]["rva"]}, {len(found["sites"])} AI call sites, trigger {found["trigger"]["site"]}; '
          f'wrote {args.output}')


if __name__ == '__main__':
    main()
