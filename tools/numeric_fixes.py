"""Discovery report and test fixture for the numeric fixes (second mask word: Feature2::numeric_resource_amount).
Static only; the game is never launched.

    python tools/numeric_fixes.py --exe <stellaris.exe> --expected-sha256 <hash> --output <report.json>
    python tools/numeric_fixes.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json --output research/private/<id>

The first form finds every site by the rules below and writes a report a reviewer copies into the manifest's
`numeric_fixes` section; the second checks the manifest against the instructions and writes numeric_fixes.bin (the
routine's bytes, for the test that runs its windows at their own RVAs).

Adopted from stellaris-engine-fixes by Anodarai (MIT, https://github.com/Anodarai/stellaris-engine-fixes,
`resource_amount_rounding`) and re-derived here on the executable:

- numeric_resource_amount. CEconomyCountryModule::AddResource(module, resource, amount) turns the amount (fixed point,
  100000 per unit) into whole units with the engine's division by 100000 (`mov rax,0x29f16b11c6d1e109 ; imul rbx ;
  sar rdx,14 ; ...`, truncating towards zero) and multiplies back. On both of its branches it narrows the whole units to
  int32 first: `cdqe` on the branch that hands the amount on to the situation code, `movsxd rax,edx` on the stockpile
  branch. Above 2,147,483,647 units (or below -2,147,483,648) the amount wraps. The fix keeps all 64 bits: `cdqe`
  becomes a two-byte NOP, `movsxd rax,edx` becomes `mov rax,rdx`. No instruction moves and no branch changes, so the
  patches cost nothing when they run.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

from binary_query import Binary
from code_patches import find_all, routine_of, text_section
from extract_test_kernels import externals

DIVIDE = '48b809e1d1c6116bf129 48f7eb 48c1fa0e 488bc2 48c1e83f'


def one(text_rva, text, what, hexpattern, maskstring):
    pattern = bytes.fromhex(hexpattern.replace(' ', ''))
    mask = [c == 'x' for c in maskstring.replace(' ', '')]
    if len(mask) != len(pattern):
        raise SystemExit(f'{what}: pattern and mask lengths differ')
    hits = find_all(text_rva, text, pattern, mask)
    if len(hits) != 1:
        raise SystemExit(f'{what}: found {len(hits)} times (expected 1)')
    return hits[0]


def routine_record(binary, rva):
    start, size = routine_of(binary, rva)
    code = binary.read(start, size)
    return dict(rva=hex(start), size=size, sha256=hashlib.sha256(code).hexdigest(),
                externals=[dict(kind=k, offset=hex(o), target=hex(t)) for k, o, t in externals(binary, code, start)])


def resource_amount(binary, text_rva, text):
    x = lambda n: 'x' * n
    # Situation branch: the division, add rax,rdx ; cdqe ; imul r9,rax,100000 ; then the handover's call.
    situation = one(text_rva, text, 'AddResource situation branch', DIVIDE + ' 4803c2 4898 4c69c8a0860100',
                    x(10) + x(3) + x(4) + x(3) + x(4) + x(3) + x(2) + x(7))
    # Stockpile branch: the division, add rdx,rax ; movsxd r8,[rsi+RES] ; mov rax,[rbp+X] ; mov rcx,[rax] ;
    # lea r9,[rcx+r8*8] ; movsxd rax,edx ; imul rcx,rax,100000 ; add [r9],rcx.
    stockpile = one(text_rva, text, 'AddResource stockpile branch',
                    DIVIDE + ' 4803d0 4c6346 00 488b45 00 488b08 4e8d0cc1 4863c2 4869c8a0860100 490109',
                    x(10) + x(3) + x(4) + x(3) + x(4) + x(3) + 'xxx?' + 'xxx?' + x(3) + x(4) + x(3) + x(7) + x(3))
    start, size = routine_of(binary, situation)
    if routine_of(binary, stockpile) != (start, size):
        raise SystemExit('numeric_resource_amount: the two branches are not in one routine')
    cdqe = situation + 27
    movsxd = stockpile + 42
    if binary.read(cdqe, 2) != b'\x48\x98' or binary.read(movsxd, 3) != b'\x48\x63\xc2':
        raise SystemExit('numeric_resource_amount: the narrowing instructions are not where expected')
    # The situation branch's multiply feeds the call's fourth argument (r9); the stockpile branch's result is added
    # to the stockpile entry. Both branches start at the same division of rbx.
    code = binary.read(start, size)
    starts = {i.address for i in binary.cs.disasm(code, start)}
    for site, length in ((cdqe, 2), (movsxd, 3)):
        if site not in starts or site + length not in starts:
            raise SystemExit(f'{site:#x}: not a whole instruction')
    resource_index = binary.read(stockpile + 30, 1)[0]
    return dict(routine=routine_record(binary, start),
                situation=dict(window=hex(situation), end=hex(situation + 36)),
                stockpile=dict(window=hex(stockpile), end=hex(stockpile + 55), resource_index=hex(resource_index),
                               frame=hex(binary.read(stockpile + 34, 1)[0])),
                patches=[dict(site=hex(cdqe), original='4898', patched='6690'),
                         dict(site=hex(movsxd), original='4863c2', patched='488bc2')])


def discover(binary):
    text_rva, text = text_section(binary)
    return dict(resource_amount=resource_amount(binary, text_rva, text))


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
    parser.add_argument('--fixture', type=Path, help='reviewed manifest; check it and write the test fixture')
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
        if strip_notes(manifest.get('numeric_fixes')) != found:
            raise SystemExit('numeric_fixes: the manifest differs from the instructions')
        routine = found['resource_amount']['routine']
        rva, size = int(routine['rva'], 16), routine['size']
        data = b'SMTNUM01' + struct.pack('<III', 1, rva, size) + binary.read(rva, size)
        args.output.mkdir(parents=True, exist_ok=True)
        (args.output / 'numeric_fixes.bin').write_bytes(data)
        (args.output / 'numeric_fixes_fixture.json').write_text(json.dumps(
            dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                 fixture='numeric_fixes.bin', sha256=hashlib.sha256(data).hexdigest(), routines=1),
            indent=2) + '\n', encoding='utf-8', newline='\n')
        print('Wrote numeric_fixes.bin with 1 routine; game was not launched')
        return
    report = dict(executable_sha256=binary.sha256, game_launched=False, status='discovery report, not a manifest', **found)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'numeric_resource_amount: 2 patches in {found["resource_amount"]["routine"]["rva"]}; wrote {args.output}')


if __name__ == '__main__':
    main()
