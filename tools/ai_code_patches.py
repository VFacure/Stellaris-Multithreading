"""Discovery report and test fixture for the AI code patches (features ai_war_distance and ai_survey_monthly).
Static only; the game is never launched.

    python tools/ai_code_patches.py --exe <stellaris.exe> --expected-sha256 <hash> --output <report.json>
    python tools/ai_code_patches.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json
                                    --output research/private/<id>

The first form finds each site by the rules below and writes a report to copy into the manifest's
`code_patches` table. The second writes the private fixture ai_code_patches.bin (the format of code_patches.bin) from
the reviewed manifest only, for these two features.

Both fixes are adopted from stellaris-engine-fixes by Anodarai (MIT, https://github.com/Anodarai/stellaris-engine-fixes,
`war_distance_slope` and `survey_blacklist_monthly`) and re-derived here on the executable:

- ai_war_distance: CalcGoingToWarScoreAgainst scales a war target's score by
      factor = max(WAR_DECLARATION_MINIMUM_SCORE, 1.0 - d * WAR_DECLARATION_MALUS)   for d > WAR_DECLARATION_MALUS_DISTANCE
  where d is the distance in jumps (0 when bordering). The define's own comment says the malus is "per jump above the
  malus distance", so a target one jump past the distance is not meant to lose d * MALUS at once.
  The 11 bytes `cmp ebp,[DIST] ; jle skip ; movsxd rax,ebp` become `mov eax,ebp ; sub eax,[DIST] ; jle skip ; nop`,
  so the engine's own `imul rax,[MALUS]` that follows multiplies d - DIST (positive there, zero-extended) instead of d.
  Every define operand is checked against the defines map (NAI category) and the skip target against the clamp's end.
- ai_survey_monthly: an AI's MonthlyUpdate empties its list of systems its science ships could not survey only in the
  month equal to `country id % 12`: `cmp ecx,r8d ; jne +4 ; mov [rsi+5Ch],r14d` with r14d = 0. The `jne` becomes a
  two-byte NOP, so the list is emptied every month and each listed system is tried again once a month.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

from binary_query import Binary
from code_patches import external_records, find_all, routine_of, text_section
from builds import defines_map
from extract_test_kernels import externals

FEATURE_BITS = dict(ai_war_distance=1 << 49, ai_survey_monthly=1 << 50)
# The defines map of the executable being read (tools/defines_map.py writes one per build); set in main.
ACTIVE_SHA = None


def defines_by_address():
    rows = defines_map(ACTIVE_SHA)
    return {int(r['address'], 16): f'{r["category"]}::{r["name"]}' for r in rows}


def rip_target(binary, rva):
    ins = next(binary.cs.disasm(binary.read(rva, 16), rva))
    return ins, ins.address + ins.size + ins.disp


def war_distance_site(binary, text_rva, text):
    # test sil,sil ; mov r9d,100000 ; cmovne ebp,r14d ; cmp ebp,[rip+A] ; jle +B ; movsxd rax,ebp ; imul rax,[rip+C] ;
    # sub r9,rax ; mov rax,r9 ; mov r9,[rip+D] ; cmp r9,rax ; cmovl r9,rax
    head = bytes.fromhex('4084f641b9a0860100410f45ee3b2d000000007e004863c5480faf05000000004c2bc8498bc14c8b0d000000004c3bc84c0f4cc8')
    mask = [1] * 15 + [0] * 4 + [1] + [0] + [1] * 7 + [0] * 4 + [1] * 9 + [0] * 4 + [1] * 7
    hits = find_all(text_rva, text, head, mask)
    if len(hits) != 1:
        raise SystemExit(f'ai_war_distance: the distance malus was found {len(hits)} times (expected 1)')
    site = hits[0] + 13
    names = defines_by_address()
    _, distance = rip_target(binary, site)
    _, malus = rip_target(binary, site + 11)
    _, minimum = rip_target(binary, site + 25)
    wanted = {distance: 'NAI::WAR_DECLARATION_MALUS_DISTANCE', malus: 'NAI::WAR_DECLARATION_MALUS',
              minimum: 'NAI::WAR_DECLARATION_MINIMUM_SCORE'}
    for address, name in wanted.items():
        if names.get(address) != name:
            raise SystemExit(f'ai_war_distance: {address:#x} is {names.get(address)}, expected {name}')
    skip = site + 8 + struct.unpack('<b', binary.read(site + 7, 1))[0]
    clamp_end = hits[0] + len(head)
    if skip != clamp_end:
        raise SystemExit(f'ai_war_distance: the skip lands at {skip:#x}, not after the clamp at {clamp_end:#x}')
    # mov eax,ebp ; sub eax,[DIST] ; jle skip ; nop   (the engine's imul rax,[MALUS] follows, unchanged)
    patched = (bytes.fromhex('89e8') + b'\x2b\x05' + struct.pack('<i', distance - (site + 8)) +
               b'\x7e' + struct.pack('<b', skip - (site + 10)) + b'\x90')
    start, size = routine_of(binary, site)
    return dict(name='ai_war_distance', feature='ai_war_distance', routine_rva=start, routine_size=size, site=site,
                original=binary.read(site, 11), patched=patched,
                evidence=dict(distance_define=hex(distance), malus_define=hex(malus), minimum_define=hex(minimum),
                              skip=hex(skip)))


def survey_site(binary, text_rva, text):
    # mov r8d,[rbx+128h] ; mov ecx,[rbp+20h] ; mov eax,0AAAAAAABh ; mul ecx ; shr edx,3 ; lea eax,[rdx+rdx*2] ;
    # shl eax,2 ; sub ecx,eax ; xor r14d,r14d ; cmp ecx,r8d ; jne +4 ; mov [rsi+5Ch],r14d
    head = bytes.fromhex('448b83280100008b4d20b8abaaaaaaf7e1c1ea038d0452c1e0022bc84533f6413bc875044489765c')
    hits = find_all(text_rva, text, head)
    if len(hits) != 1:
        raise SystemExit(f'ai_survey_monthly: the yearly clear was found {len(hits)} times (expected 1)')
    site = hits[0] + 34
    if binary.read(site, 2) != b'\x75\x04' or binary.read(site + 2, 4) != bytes.fromhex('4489765c'):
        raise SystemExit('ai_survey_monthly: the branch does not skip exactly the clear')
    # The month is read from a global object loaded just before: mov rbx,[rip+X].
    ins, _ = rip_target(binary, hits[0] - 7)
    if ins.mnemonic != 'mov' or not ins.op_str.startswith('rbx, qword ptr [rip'):
        raise SystemExit('ai_survey_monthly: the month is not read from a global object')
    start, size = routine_of(binary, site)
    return dict(name='ai_survey_monthly', feature='ai_survey_monthly', routine_rva=start, routine_size=size, site=site,
                original=binary.read(site, 2), patched=bytes.fromhex('6690'), evidence=dict(rule=hex(hits[0])))


def fixture(binary, manifest_path, output):
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    patches = [p for p in manifest['code_patches'] if p['feature'] in FEATURE_BITS]
    if sorted(p['feature'] for p in patches) != sorted(FEATURE_BITS):
        raise SystemExit('The manifest must hold exactly one patch for each AI code patch feature')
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
        data += struct.pack('<IIII', FEATURE_BITS[patch['feature']] >> 32, size, site - rva, len(original))
        data += original.ljust(16, b'\0') + patched.ljust(16, b'\0') + struct.pack('<I', len(records)) + code
        for kind, offset, disp, target in records:
            data += struct.pack('<IIIQ', kind, offset, disp, target)
    output.mkdir(parents=True, exist_ok=True)
    (output / 'ai_code_patches.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='ai_code_patches.bin', sha256=hashlib.sha256(data).hexdigest(), patches=len(patches),
                  feature_field='feature bit >> 32')
    (output / 'ai_code_patches_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8',
                                                         newline='\n')
    print(f'Wrote ai_code_patches.bin with {len(patches)} patches; game was not launched')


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
        global ACTIVE_SHA
        ACTIVE_SHA = binary.sha256
    except ValueError as error:
        raise SystemExit(str(error))
    if args.fixture:
        fixture(binary, args.fixture, args.output)
        return
    text_rva, text = text_section(binary)
    found = []
    for rule in (war_distance_site, survey_site):
        patch = rule(binary, text_rva, text)
        code = binary.read(patch['routine_rva'], patch['routine_size'])
        ext = externals(binary, code, patch['routine_rva'])
        found.append(dict(name=patch['name'], feature=patch['feature'], site=hex(patch['site']),
                          original=patch['original'].hex(), patched=patch['patched'].hex(),
                          routine=dict(rva=hex(patch['routine_rva']), size=patch['routine_size'],
                                       sha256=hashlib.sha256(code).hexdigest(),
                                       externals=[dict(kind=k, offset=hex(o), target=hex(t)) for k, o, t in ext]),
                          evidence=patch['evidence']))
    report = dict(executable_sha256=binary.sha256, game_launched=False, status='discovery report, not a manifest',
                  code_patches=found)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'{len(found)} patch sites; wrote {args.output}')


if __name__ == '__main__':
    main()
