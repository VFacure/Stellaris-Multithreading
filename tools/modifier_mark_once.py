"""Discovery report, manifest section and test fixture for feature modifier_mark_once. Static only; the game is never
launched.

    python tools/modifier_mark_once.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json --output <report.json>
    python tools/modifier_mark_once.py --exe <stellaris.exe> --manifest research/builds/<id>/manifest.json --write
    python tools/modifier_mark_once.py --exe <stellaris.exe> --fixture research/builds/<id>/manifest.json --output research/private/<id>

Five routines that add a modifier to a running sum end with `or dword ptr [definitions + index * 0xb0 + 0xa8],
0x20000000`, marking the modifier's definition as used. The feature runs that store only when the bit is clear
(src/modifier_mark_once.hpp). Its thunk tests and stores the very address the `or` names, whatever the registers hold,
so the proof is about the sites, not their values.

Rules, checked on the executable:

- The sites are every `or dword ptr [base + index + 0xa8], 0x20000000` in the 11-byte form `81 8c <sib> a8 00 00 00 00
  00 00 20` (no REX, scale 1) inside a routine that loads the definitions' global (strike_craft_speed's
  modifier_defs_global, which tools/strike_craft_speed.py proves); EXPECTED_SITES of them.
- No branch of the site's routine lands inside the site's 11 bytes (after its first).
- After each site, on every path, SF and PF are written before anything reads them: the thunk leaves ZF, CF and OF as
  the `or` does (ZF clear, CF and OF clear) but may leave SF and PF otherwise. A call, a return or a jump to another
  routine's entry ends a path (flags do not cross them in the x64 calling convention).
- WRITERS lists, as evidence, every instruction of the routines that load the definitions' global that writes a +0xa8
  field; the feature does not rely on any of them.

The fixture modifier_mark_once.bin holds each site's routine.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

from capstone import x86

from binary_query import Binary
from strike_craft_speed import describe

EXPECTED_SITES = 5
SITE = bytes([0x81, 0x8c, 0x00, 0xa8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x20])
SF_PF_TEST = x86.X86_EFLAGS_TEST_SF | x86.X86_EFLAGS_TEST_PF
SF_WRITE = (x86.X86_EFLAGS_MODIFY_SF | x86.X86_EFLAGS_RESET_SF | x86.X86_EFLAGS_SET_SF | x86.X86_EFLAGS_UNDEFINED_SF)
PF_WRITE = (x86.X86_EFLAGS_MODIFY_PF | x86.X86_EFLAGS_RESET_PF | x86.X86_EFLAGS_SET_PF | x86.X86_EFLAGS_UNDEFINED_PF)


def instructions(binary, span):
    return list(binary.cs.disasm(binary.read(span[0], span[1] - span[0]), span[0]))


def flags_dead_after(binary, span, start):
    """Every path from `start` writes SF and PF before it reads either. Returns the instructions walked."""
    by_address = {}
    seen, work, walked = set(), [start], 0
    while work:
        at = work.pop()
        while True:
            if at in seen:
                break
            seen.add(at)
            if not span[0] <= at < span[1]:
                # Out of the routine's unwind range: only another routine's entry is a call-like end.
                if binary.enclosing(at) and binary.enclosing(at)[0] == at:
                    break
                raise SystemExit(f'{start:#x}: a path leaves the routine at {at:#x}')
            if at not in by_address:
                ins = next(binary.cs.disasm(binary.read(at, 16), at), None)
                if ins is None:
                    raise SystemExit(f'{at:#x}: no instruction')
                by_address[at] = ins
            ins = by_address[at]
            walked += 1
            flags = ins.eflags if hasattr(ins, 'eflags') else 0
            if flags & SF_PF_TEST:
                raise SystemExit(f'{ins.address:#x}: `{ins.mnemonic} {ins.op_str}` reads SF or PF after a mark site')
            if ins.mnemonic in ('call', 'ret', 'int3', 'ud2'):
                break
            if flags & SF_WRITE and flags & PF_WRITE:
                break
            if ins.mnemonic.startswith('j'):
                op = ins.operands[0]
                if op.type != x86.X86_OP_IMM:
                    raise SystemExit(f'{ins.address:#x}: an indirect jump after a mark site')
                target = op.imm
                if ins.mnemonic == 'jmp':
                    at = target
                    continue
                work.append(target)
            at = ins.address + ins.size
    return walked


def main_discovery(binary, manifest):
    defs = int(manifest['strike_craft_speed']['modifier_defs_global'], 16)
    routines = sorted({binary.enclosing(int(r['rva'], 16)) for r in binary.address_refs(defs)} - {None})
    sites, writers, walked = [], [], 0
    for span in routines:
        ins = instructions(binary, span)
        targets = set()
        for i in ins:
            for op in i.operands:
                if i.mnemonic.startswith(('j', 'call')) and op.type == x86.X86_OP_IMM:
                    targets.add(op.imm)
            for op in i.operands:
                if op.type == x86.X86_OP_MEM and op.mem.disp == 0xa8 and op.mem.base != x86.X86_REG_RIP and \
                        op.access & 2 and i.mnemonic != 'lea':
                    writers.append(f'{i.address:#x}: {i.mnemonic} {i.op_str}')
        for i in ins:
            raw = bytes(i.bytes)
            if len(raw) != 11 or raw[:2] != SITE[:2] or raw[3:] != SITE[3:]:
                continue
            sib = raw[2]
            if sib >> 6 or (sib >> 3) & 7 == 4 or sib & 7 == 5:
                raise SystemExit(f'{i.address:#x}: a mark site whose SIB the thunk does not take ({sib:#x})')
            inside = [t for t in targets if i.address < t < i.address + 11]
            if inside:
                raise SystemExit(f'{i.address:#x}: a branch lands inside the mark site ({[hex(t) for t in inside]})')
            walked += flags_dead_after(binary, span, i.address + 11)
            sites.append(dict(routine=describe(binary, span[0], span[1] - span[0]), site=hex(i.address), sib=sib))
    if len(sites) != EXPECTED_SITES:
        raise SystemExit(f'{len(sites)} mark sites (reviewed {EXPECTED_SITES}): {[s["site"] for s in sites]}')
    return dict(sites=sites, definitions_global=hex(defs), routines_loading_definitions=len(routines),
                flags_walked=walked, writers_a8=writers)


KIND_CODES = dict(call=0, jump=1, rip=2, gs=3)
REVIEWED_KEYS = ('sites', 'definitions_global')
NOTE = ('Second mask word, bit 12. Five routines that add a modifier to a running sum end with `or dword ptr [definitions '
        '+ index * 0xb0 + 0xa8], 0x20000000` (SITES), marking the definition used; four run on every engine thread in the '
        'modifier flush. The mark stays set, so nearly every later store writes back the value already there and dirties a '
        'line the other cores read. Each site becomes a jump to a thunk that tests the bit and runs the engine\'s own store '
        'only when it is clear: memory ends as the engine leaves it. The tool proves SF and PF are written again before '
        'anything reads them after every site. Evidence (not relied on): WRITERS instructions write a +0xa8 field in the '
        'routines that load the definitions. Off by default until its first bench. Proof: tests/modifier_mark_once_test.cpp, '
        'discovery: tools/modifier_mark_once.py.')


def write_manifest(binary, manifest_path):
    raw = manifest_path.read_bytes().decode('utf-8')
    manifest = json.loads(raw)
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    found = main_discovery(binary, manifest)
    manifest['modifier_mark_once'] = {k: found[k] for k in ('sites', 'definitions_global')}
    note = NOTE.replace('(SITES)', '(' + ', '.join(s['site'] for s in found['sites']) + ')').replace(
        'WRITERS', str(len(found['writers_a8'])))
    manifest['features']['modifier_mark_once'] = dict(bit=2**12, word=2, state='standalone passed', note=note)
    text = json.dumps(manifest, indent=2) + '\n'
    if '\r\n' in raw:
        text = text.replace('\n', '\r\n')
    manifest_path.write_bytes(text.encode('utf-8'))
    print(f'{manifest_path}: modifier_mark_once written ({len(found["sites"])} sites, {found["flags_walked"]} '
          f'instructions walked, {len(found["writers_a8"])} +0xa8 writers listed)')


def fixture(binary, manifest_path, output):
    """modifier_mark_once.bin: b'SMTMMO01'; the routine count; per routine its rva, size and bytes."""
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    if manifest['executable']['sha256'] != binary.sha256:
        raise SystemExit('The manifest names another executable')
    stored = manifest['modifier_mark_once']
    found = main_discovery(binary, manifest)
    for key in REVIEWED_KEYS:
        if stored[key] != found[key]:
            raise SystemExit(f'modifier_mark_once.{key}: the reviewed manifest says {stored[key]}, the code {found[key]}')
    data = bytearray(b'SMTMMO01' + struct.pack('<I', len(stored['sites'])))
    for s in stored['sites']:
        r = s['routine']
        rva, size = int(r['rva'], 16), r['size']
        data += struct.pack('<QI', rva, size) + binary.read(rva, size)
    output.mkdir(parents=True, exist_ok=True)
    (output / 'modifier_mark_once.bin').write_bytes(bytes(data))
    record = dict(build_id=manifest['build_id'], executable_sha256=binary.sha256, game_launched=False,
                  fixture='modifier_mark_once.bin', sha256=hashlib.sha256(data).hexdigest())
    (output / 'modifier_mark_once_fixture.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    print('Wrote modifier_mark_once.bin; game was not launched')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', required=True)
    parser.add_argument('--fixture', type=Path)
    parser.add_argument('--manifest', type=Path, help='the reviewed manifest (strike_craft_speed names the definitions)')
    parser.add_argument('--write', action='store_true')
    parser.add_argument('--output', type=Path)
    args = parser.parse_args()
    source = args.fixture or args.manifest
    if not source:
        parser.error('supply --manifest or --fixture')
    expected = json.loads(source.read_text(encoding='utf-8'))['executable']['sha256']
    try:
        binary = Binary(args.exe, expected_sha256=expected)
    except ValueError as error:
        raise SystemExit(str(error))
    if args.fixture:
        if not args.output:
            parser.error('--fixture needs --output')
        fixture(binary, args.fixture, args.output)
        return
    if args.write:
        write_manifest(binary, args.manifest)
        return
    result = main_discovery(binary, json.loads(args.manifest.read_text(encoding='utf-8')))
    if not args.output:
        parser.error('--output is required for a discovery report')
    report = dict(executable_sha256=binary.sha256, game_launched=False, status='discovery report, not a manifest',
                  modifier_mark_once=result)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8', newline='\n')
    print(f'{len(result["sites"])} sites: {[s["site"] for s in result["sites"]]}; {result["flags_walked"]} instructions '
          f'walked; {len(result["writers_a8"])} +0xa8 writers listed; wrote {args.output}')


if __name__ == '__main__':
    main()
