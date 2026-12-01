"""Extract the private fixtures of the parallel line (bits 128 and up) for one reviewed build. Static only.

    python tools/extract_parallel_fixtures.py --manifest research/builds/<id>/manifest.json --exe <stellaris.exe>
                                              --output research/private/<id>

Two fixtures:

- `multiplayer_flag.bin`: the multiplayer guard routine (`multiplayer_flag`), the engine's own evaluator of the
  script trigger `is_multiplayer`. Its decoded instructions must hold exactly one external reference: the
  RIP-relative load of `global_rva` at the listed offset.
- `country_random.bin`: the engine's random-number entry, for the per-country streams of the country split. The file
  is a header of little-endian 64-bit words (magic, routine RVA, routine size, then the RVAs of RANDOM_GLOBALS in
  order) followed by the routine's bytes. Its external references must be exactly the reviewed ones.

The executable must match the manifest's SHA-256 and each routine its reviewed hash. Never redistribute fixtures;
they are bytes of the locally installed game.
"""
import argparse
import hashlib
import json
import struct
from pathlib import Path

import capstone

from binary_query import Binary

GUARD = 'multiplayer_flag'
RANDOM = 'country_random'
RANDOM_MAGIC = 0x314d4f444e415243  # 'CRANDOM1'
# Header order of the globals the random entry touches. tests/country_rng_test.cpp reads them in this order.
RANDOM_GLOBALS = ('thread_check_enabled', 'thread_check_off', 'forbidden_area', 'counter', 'seed', 'counter_mirror',
                  'log_draws', 'record_draws')
# Reviewed identity of the random entry per build. It moves into the build manifest with the first hook that uses it.
# 4.6.0: the only user of 'Calling random outside of the main thread!'. Value = mix(seed, counter); counter += 1 and
# is copied to counter_mirror. The two thread checks and the two reporting paths are gated by the byte flags.
RANDOM_ROUTINES = {
    '4_6_0_6b23d65a': dict(
        rva=0x1c2df80, size=263, sha256='89075b3fde60f294e154af224e8c9cda12aecad0bbf0fcc44ff96462855a08da',
        globals=dict(thread_check_enabled=0x3381ff8, thread_check_off=0x3381c51, forbidden_area=0x2a29660,
                     counter=0x334de08, seed=0x334de0c, counter_mirror=0x3381b78, log_draws=0x3381c53,
                     record_draws=0x3381c52),
        externals=[('rip', 0x1f, 0x3381ff8), ('call', 0x2a, 0x1cdf6a0), ('rip', 0x35, 0x3381c51),
                   ('rip', 0x3e, 0x275a6f0), ('call', 0x4a, 0x1c2e090), ('rip', 0x4f, 0x2a29660),
                   ('rip', 0x58, 0x275a720), ('call', 0x64, 0x1c2e090), ('rip', 0x69, 0x334de08),
                   ('rip', 0x70, 0x334de0c), ('rip', 0x80, 0x334de08), ('rip', 0x87, 0x3381b78),
                   ('rip', 0xc2, 0x3381c53), ('rip', 0xd0, 0x262ccec), ('call', 0xdc, 0x1cfb6a0),
                   ('rip', 0xe1, 0x3381c52), ('call', 0xf5, 0x1c2d6b0)]),
    # 4.6.1: the same routine (same shape) at its new place, every address through tools/build_map.py.
    '4_6_1_9b78ebc2': dict(
        rva=0x1c35680, size=263, sha256='6345c5db469d08b7f1dd83a14198d5830bd2e4d870a0552d0403ce974ecd4fd9',
        globals=dict(thread_check_enabled=0x338e1b8, thread_check_off=0x338de21, forbidden_area=0x2a35688, counter=0x3359fb8, seed=0x3359fbc, counter_mirror=0x338dd50, log_draws=0x338de23, record_draws=0x338de22),
        externals=[('rip', 0x1f, 0x338e1b8), ('call', 0x2a, 0x1ce6da0), ('rip', 0x35, 0x338de21), ('rip', 0x3e, 0x2765308), ('call', 0x4a, 0x1c35790), ('rip', 0x4f, 0x2a35688), ('rip', 0x58, 0x2765288), ('call', 0x64, 0x1c35790), ('rip', 0x69, 0x3359fb8), ('rip', 0x70, 0x3359fbc), ('rip', 0x80, 0x3359fb8), ('rip', 0x87, 0x338dd50), ('rip', 0xc2, 0x338de23), ('rip', 0xd0, 0x2637398), ('call', 0xdc, 0x1d02da0), ('rip', 0xe1, 0x338de22), ('call', 0xf5, 0x1c34db0)]),
}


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


def random_fixture(binary, routine):
    rva, size = routine['rva'], routine['size']
    code = binary.read(rva, size)
    if hashlib.sha256(code).hexdigest() != routine['sha256']:
        raise SystemExit(f'{RANDOM}: bytes do not match the reviewed hash')
    found, decoded = external_references(binary, rva, size, code)
    if decoded != size or code[-1] != 0xc3:
        raise SystemExit(f'{RANDOM}: does not decode completely to a final ret')
    if found != routine['externals']:
        raise SystemExit(f'{RANDOM}: external references {found} differ from the reviewed ones')
    words = [RANDOM_MAGIC, rva, size] + [routine['globals'][name] for name in RANDOM_GLOBALS]
    return struct.pack(f'<{len(words)}Q', *words) + code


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
    routine = RANDOM_ROUTINES.get(manifest['build_id'])
    if routine:
        target = args.output / f'{RANDOM}.bin'
        target.write_bytes(random_fixture(binary, routine))
        print(f'{target}: routine of {routine["size"]} bytes, sha256 {routine["sha256"]}')


if __name__ == '__main__':
    main()
