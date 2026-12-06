"""Extract the private fixtures of the parallel line (bits 128 and up) for one reviewed build. Static only.

    python tools/extract_parallel_fixtures.py --manifest research/builds/<id>/manifest.json --exe <stellaris.exe>
                                              --output research/private/<id>

One fixture:

- `multiplayer_flag.bin`: the multiplayer guard routine (`multiplayer_flag`), the engine's own evaluator of the
  script trigger `is_multiplayer`. Its decoded instructions must hold exactly one external reference: the
  RIP-relative load of `global_rva` at the listed offset.

The executable must match the manifest's SHA-256 and each routine its reviewed hash. Never redistribute fixtures;
they are bytes of the locally installed game.
"""
import argparse
import hashlib
import json
from pathlib import Path

import capstone

from binary_query import Binary

GUARD = 'multiplayer_flag'


def external_references(binary, rva, size, code):
    found, decoded = [], 0
    for ins in binary.cs.disasm(code, rva):
        decoded += ins.size
        for op in ins.operands:
            if op.type == capstone.CS_OP_MEM and op.mem.base == capstone.x86.X86_REG_RIP:
                found.append(('rip', ins.address - rva, ins.address + ins.size + op.mem.disp))
        if (ins.mnemonic == 'call' or ins.mnemonic.startswith('j')) and ins.operands[0].type == capstone.CS_OP_IMM:
            if not rva <= ins.operands[0].imm < rva + size:
                found.append(('call' if ins.mnemonic == 'call' else 'jump', ins.address - rva, ins.operands[0].imm))
    return found, decoded


def guard_fixture(binary, guard):
    rva, size = int(guard['rva'], 16), guard['size']
    code = binary.read(rva, size)
    if hashlib.sha256(code).hexdigest() != guard['sha256']:
        raise SystemExit(f'{GUARD}: bytes do not match the reviewed hash')
    found, decoded = external_references(binary, rva, size, code)
    if decoded != size or code[-1] != 0xc3:
        raise SystemExit(f'{GUARD}: does not decode completely to a final ret')
    expected = [(e['kind'], int(e['offset'], 16), int(e['target'], 16)) for e in guard['externals']]
    if found != expected or expected[0][2] != int(guard['global_rva'], 16):
        raise SystemExit(f'{GUARD}: external references {found} differ from the manifest {expected}')
    return code


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--manifest', type=Path, required=True)
    parser.add_argument('--exe', default=r'D:\SteamLibrary\steamapps\common\Stellaris\stellaris.exe')
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    manifest = json.loads(args.manifest.read_text(encoding='utf-8'))
    try:
        binary = Binary(args.exe, expected_sha256=manifest['executable']['sha256'])
    except ValueError as exc:
        parser.exit(2, f'{exc}\n')
    if GUARD not in manifest['routines']:
        parser.exit(3, f'{manifest["build_id"]} has no {GUARD} routine; it offers no parallel feature\n')
    code = guard_fixture(binary, manifest['routines'][GUARD])
    args.output.mkdir(parents=True, exist_ok=True)
    target = args.output / f'{GUARD}.bin'
    target.write_bytes(code)
    print(f'{target}: {len(code)} bytes, sha256 {hashlib.sha256(code).hexdigest()}')


if __name__ == '__main__':
    main()
